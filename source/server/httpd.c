#include "httpd.h"
#include "config.h"
#include "onem2m.h"
#include "util.h"

#include <pthread.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <pthread.h>
#include <fcntl.h>
#include <openssl/ssl.h>
#include <openssl/err.h>

#ifndef HTTPS_VERIFY_PEER
#define HTTPS_VERIFY_PEER 1
#endif

#define MAX_CONNECTIONS 1024
#define BUF_SIZE 65535
#define QUEUE_SIZE 128

int listenfd;
int clients[MAX_CONNECTIONS];
static void start_server(const char *);
static void respond(int);
extern void route(oneM2MPrimitive *o2pt);

static char *buf[MAX_CONNECTIONS];

// Client request

void *respond_thread(void *ps)
{
    int slot = *((int *)ps);
    respond(slot);
    close(clients[slot]);
    clients[slot] = -1;
    pthread_detach(pthread_self());
    return NULL;
}

void serve_forever(const char *PORT)
{
    struct sockaddr_in clientaddr;
    socklen_t addrlen = 0;

    int slot = 0;
    int slots[MAX_CONNECTIONS];
    for (int i = 0; i < MAX_CONNECTIONS; i++)
    {
        slots[i] = i;
        clients[i] = -1;
    }

    start_server(PORT);
    logger("HTTP", LOG_LEVEL_INFO, "Server started %shttp://127.0.0.1:%s%s", "\033[92m", PORT, "\033[0m");
    // Ignore SIGCHLD to avoid zombie threads
    signal(SIGCHLD, SIG_IGN);
    // ACCEPT connections
    int on = 1;
    struct timeval tv;
    tv.tv_sec = SOCKET_TIMEOUT;
    tv.tv_usec = 0;
    while (1)
    {
        clients[slot] = accept(listenfd, (struct sockaddr *)&clientaddr, &addrlen);
        setsockopt(clients[slot], IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        // set timeout for socket
        setsockopt(clients[slot], SOL_SOCKET, SO_RCVTIMEO, (char *)&tv, sizeof(tv));
        if (clients[slot] < 0)
        {
            perror("accept() error");
            // exit(1);
            clients[slot] = -1;
        }
        else
        {
            pthread_t thread_id;
            if (MONO_THREAD)
            {
                respond(slot);
                close(clients[slot]);
                clients[slot] = -1;
            }
            else
            {
                pthread_create(&thread_id, NULL, respond_thread, (void *)&slots[slot]);
            }
        }
        while (clients[slot] != -1)
            slot = (slot + 1) % MAX_CONNECTIONS;
    }
}

// start server
void start_server(const char *port)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    // create socket
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "0.0.0.0", &(addr.sin_addr.s_addr));
    addr.sin_port = htons(atoi(port));
    listenfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int option = 1;
    struct linger
    {
        int l_onoff;
        int l_linger;
    };
    struct linger _linger;
    _linger.l_onoff = 0;
    _linger.l_linger = 0;

    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &option, sizeof(option));
    setsockopt(listenfd, IPPROTO_TCP, TCP_NODELAY, &option, sizeof(option));
#ifdef TCP_KEEPALIVE
    setsockopt(listenfd, IPPROTO_TCP, TCP_KEEPALIVE, &option, sizeof(option));
#endif
    if (listenfd == -1)
    {
        perror("socket() error");
        exit(1);
    }
    // bind socket to address
    if (bind(listenfd, (struct sockaddr*)&addr, sizeof(addr)) == -1)
    {
        perror("bind() error");
        exit(1);
    }

    if (listen(listenfd, QUEUE_SIZE) != 0)
    {
        perror("listen() error");
        exit(1);
    }
}

// get header by name
char *search_header(header_t *h, const char *name)
{
    if (h == NULL)
        return NULL;
    header_t *ptr = h;
    // logger("HTTP", LOG_LEVEL_DEBUG, "search_header: %s", name);
    while (ptr)
    {
        // logger("HTTP", LOG_LEVEL_DEBUG, "hit: %s", ptr->name);
        // an unfilled list head is left behind when no header parsed
        if (ptr->name && strcasecmp(ptr->name, name) == 0)
            return ptr->value;
        ptr = ptr->next;
    }
    return NULL;
}

// Handle escape characters (%xx)
static void uri_unescape(char *uri)
{
    char chr = 0;
    char *src = uri;
    char *dst = uri;

    // Skip initial non encoded character
    while (*src && !isspace((int)(*src)) && (*src != '%'))
        src++;
    // Replace encoded characters with corresponding code.
    dst = src;
    while (*src && !isspace((int)(*src)))
    {
        if (*src == '+')
            chr = ' ';
        else if ((*src == '%') && src[1] && src[2])
        {
            src++;
            chr = ((*src & 0x0F) + 9 * (*src > '9')) * 16;
            src++;
            chr += ((*src & 0x0F) + 9 * (*src > '9'));
        }
        else
            chr = *src;

        *dst++ = chr;
        src++;
    }

    *dst = '\0';
}

/**
 * @brief Monotonic milliseconds, for bounding how long one message may take.
 */
static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/**
 * @brief Receive until @p want bytes are in @p dst, the peer stops, or time runs out.
 *
 * A single recv() returns whatever one TCP segment carried, so a request split
 * across segments has to be reassembled here. @p deadline bounds the whole
 * message so a peer dribbling bytes cannot hold the thread indefinitely.
 *
 * @return bytes in @p dst.
 */
static size_t recv_until(int fd, char *dst, size_t have, size_t want, long deadline)
{
    while (have < want && now_ms() < deadline)
    {
        ssize_t n = recv(fd, dst + have, want - have, 0);
        if (n <= 0)
            break;
        have += (size_t)n;
    }
    return have;
}

// client connection
void respond(int slot)
{
    HTTPRequest *req = calloc(1, sizeof(HTTPRequest));
    char buffer[BUF_SIZE] = {0};
    buf[slot] = malloc(BUF_SIZE * sizeof(char));

    if (!req || !buf[slot])
    {
        logger("HTTP", LOG_LEVEL_ERROR, "out of memory");
        free(req);
        free(buf[slot]);
        buf[slot] = NULL;
        return;
    }

    long deadline = now_ms() + SOCKET_TIMEOUT * 1000L;
    size_t total = 0;
    char *hdr_end = NULL;

    // read until the header block is complete; it may span several segments
    while (total < BUF_SIZE - 1 && now_ms() < deadline)
    {
        ssize_t n = recv(clients[slot], buf[slot] + total, BUF_SIZE - 1 - total, 0);
        if (n <= 0)
            break;
        total += (size_t)n;
        buf[slot][total] = '\0';
        if ((hdr_end = strstr(buf[slot], "\r\n\r\n")))
            break;
    }

    if (total == 0)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "Client disconnected unexpectedly");
        goto cleanup;
    }

    buf[slot][total] = '\0';
    logger("HTTP", LOG_LEVEL_DEBUG, "\n\n%s\n", buf[slot]);
    memcpy(buffer, buf[slot], total);
    buffer[total] = '\0';

    // parse_http_request tokenises its argument, so hand it the copy
    if (!parse_http_request(req, buffer, total))
        goto cleanup;

    if (req->payload_size > MAX_PAYLOAD_SIZE)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "Content-Length %d exceeds limit", req->payload_size);
        goto cleanup;
    }

    if (req->payload_size > 0 && hdr_end)
    {
        // the body may be partly here already and partly still on the wire
        size_t want = (size_t)req->payload_size;
        size_t have = total - (size_t)(hdr_end + 4 - buf[slot]);
        if (have > want)
            have = want;

        char *body = calloc(want + 1, sizeof(char));
        if (!body)
        {
            logger("HTTP", LOG_LEVEL_ERROR, "out of memory");
            goto cleanup;
        }
        memcpy(body, hdr_end + 4, have);
        have = recv_until(clients[slot], body, have, want, deadline);
        body[have] = '\0';

        if (have < want)
            logger("HTTP", LOG_LEVEL_ERROR, "payload truncated: %zu of %zu bytes", have, want);

        free(req->payload);
        req->payload = body;
    }

    if (req->payload)
        normalize_payload(req->payload);

    // call router
    handle_http_request(req, slot);

cleanup:
    free(buf[slot]);
    buf[slot] = NULL;
    free_HTTPRequest(req);
}

Operation http_parse_operation(char *method)
{
    Operation op = OP_NONE;

    if (!method)
        return op;

    if (strcmp(method, "POST") == 0)
        op = OP_CREATE;
    else if (strcmp(method, "GET") == 0)
        op = OP_RETRIEVE;
    else if (strcmp(method, "PUT") == 0)
        op = OP_UPDATE;
    else if (strcmp(method, "DELETE") == 0)
        op = OP_DELETE;
    else if (strcmp(method, "OPTIONS") == 0)
        op = OP_OPTIONS;

    return op;
}

void handle_http_request(HTTPRequest *req, int slotno)
{
    oneM2MPrimitive *o2pt = (oneM2MPrimitive *)calloc(1, sizeof(oneM2MPrimitive));
    cJSON *fcjson = NULL;
    char *header = NULL;
    bool has_resource_type = false;

    if (req->payload && strlen(req->payload) > 0)
    {
        o2pt->request_pc = cJSON_Parse(req->payload);
        if (!o2pt->request_pc)
        {
            handle_error(o2pt, RSC_BAD_REQUEST, "Invalid JSON format");
            http_respond_to_client(o2pt, slotno);
            return;
        }
    }

    if ((header = search_header(req->headers, "x-m2m-origin")))
    {
        logger("HTTP", LOG_LEVEL_DEBUG, "fr: %s", header);
        o2pt->fr = strdup(header);
    }

    if ((header = search_header(req->headers, "x-m2m-ri")))
    {
        o2pt->rqi = strdup(header);
    }
    if ((header = search_header(req->headers, "x-m2m-rsc")))
    {
        // httpd.c:287:19: error: incompatible pointer to integer conversion assigning to 'int' from 'char *' [-Wint-conversion]
        o2pt->rsc = atoi(header);
    }

    if ((header = search_header(req->headers, "x-m2m-rvi")))
    {
        o2pt->rvi = to_rvi(header);
    }
    else
    {
        o2pt->rvi = RVI_NONE;
    }

    if ((header = search_header(req->headers, "content-type")))
    {
        if (strstr(header, "ty="))
        {
            has_resource_type = true;
            o2pt->ty = atoi(strstr(header, "ty=") + 3);
        }
        else
        {
            o2pt->ty = 0;
        }
    }

    if (req->uri)
    {
        if (req->uri[1] == '~' && req->uri[2] == '/')
        { // SP relative
            o2pt->to = (char *)calloc(sizeof(char), (strlen(req->uri + 1) + 2));
            o2pt->to[0] = '/';
            strcat(o2pt->to, req->uri + 3);
        }
        else if (req->uri[1] == '_' && req->uri[2] == '/')
        { // absolute
            o2pt->to = (char *)calloc(sizeof(char), (strlen(req->uri + 1) + 2));
            o2pt->to[0] = '/';
            o2pt->to[1] = '/';
            strcat(o2pt->to, req->uri + 3);
        }
        else
        {
            o2pt->to = strdup(req->uri + 1);
        }

        logger("HTTP", LOG_LEVEL_DEBUG, "to: %s", o2pt->to);
    }

#ifdef UPPERTESTER
    char *utcmd = search_header(req->headers, UPPERTESTER_CMD_HEADER);
    if (utcmd || (o2pt->to && !strcmp(o2pt->to, UPPERTESTER_URI)))
    {
        o2pt->op = OP_UPPERTESTER;
        if (utcmd)
            o2pt->utcmd = strdup(utcmd);
    }
    else
    {
        o2pt->op = http_parse_operation(req->method);
    }
#else
    o2pt->op = http_parse_operation(req->method);
    logger("HTTP", LOG_LEVEL_INFO, "Request : %s (%d)", req->method, o2pt->op);

#endif
    // Setting default rcn
    switch (o2pt->op)
    {
    case OP_CREATE:
    case OP_RETRIEVE:
    case OP_UPDATE:
        o2pt->rcn = RCN_ATTRIBUTES;
        break;
    case OP_DELETE:
        o2pt->rcn = RCN_NOTHING;
        break;
    }

    /* get client ip address */
    struct sockaddr_in client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    getpeername(clients[slotno], (struct sockaddr *)&client_addr, &client_addr_len);
    o2pt->ip = (char *)calloc(sizeof(char), (INET_ADDRSTRLEN + 1));
    logger("HTTP", LOG_LEVEL_INFO, "Client connected %d.%d.%d.%d",
           (int)(client_addr.sin_addr.s_addr & 0xFF), (int)((client_addr.sin_addr.s_addr & 0xFF00) >> 8), (int)((client_addr.sin_addr.s_addr & 0xFF0000) >> 16), (int)((client_addr.sin_addr.s_addr & 0xFF000000) >> 24));

    inet_ntop(AF_INET, &(client_addr.sin_addr.s_addr), o2pt->ip, INET_ADDRSTRLEN);
    logger("HTTP", LOG_LEVEL_DEBUG, "ip: %s", o2pt->ip);

    if (o2pt->op == OP_CREATE)
    {
        cJSON *sgn = o2pt->request_pc
            ? cJSON_GetObjectItem(o2pt->request_pc, "m2m:sgn")
            : NULL;
        if (!has_resource_type && cJSON_IsObject(sgn))
        {
            o2pt->op = OP_NOTIFY;
        }
    }
    else if (o2pt->op == OP_OPTIONS)
    {
        o2pt->rsc = RSC_OK;
        http_respond_to_client(o2pt, slotno);
        free_o2pt(o2pt);
        return;
    }
    o2pt->errFlag = false;

    if (req->qs && strlen(req->qs) > 0)
    {
        cJSON *qs = qs_to_json(req->qs);
        if (!parse_qs(qs)) {
            handle_error(o2pt, RSC_BAD_REQUEST, "Invalid Query String Format");
        }
        char *qs_dbg = cJSON_PrintUnformatted(qs);
        logger("HTTP", LOG_LEVEL_DEBUG, "Parsed Query String: %s", qs_dbg ? qs_dbg : "(null)");
        free(qs_dbg);

        if (cJSON_GetObjectItem(qs, "drt"))
        {
            o2pt->drt = cJSON_GetObjectItem(qs, "drt")->valueint;
            if (o2pt->drt != 1 && o2pt->drt != 2) handle_error(o2pt, RSC_BAD_REQUEST, "Invalid Discovery Reesult Type (drt) value");
            cJSON_DeleteItemFromObject(qs, "drt");
        }
        else
        {
            o2pt->drt = DRT_STRUCTURED;
        }

        if (cJSON_GetObjectItem(qs, "fu"))
        {
            FilterUsage fu = cJSON_GetObjectItem(qs, "fu")->valueint;
            if (fu < 1 || fu > 4) handle_error(o2pt, RSC_BAD_REQUEST, "Invalid Filter Usage (fu) value");
            switch (fu) {
            case FU_DISCOVERY:
                o2pt->op = OP_DISCOVERY;
                o2pt->rcn = RCN_DISCOVERY_RESULT_REFERENCES;
                break;
            }
            // NOTE: keep fu in fc instead of deleting it here. Local
            // discovery only reads o2pt->op/o2pt->rcn (see main.c's
            // OP_DISCOVERY branch), but forwarded requests pass fc
            // through fc_to_qs() to the remote CSE as-is — deleting fu
            // here would strip the only signal telling the remote CSE
            // this is a discovery request, causing it to be misprocessed
            // as a plain retrieve 
        }

        if (cJSON_GetObjectItem(qs, "rcn"))
        {
            o2pt->rcn = cJSON_GetObjectItem(qs, "rcn")->valueint;
            if (o2pt->rcn < 0 || o2pt->rcn > 12)
                handle_error(o2pt, RSC_BAD_REQUEST, "Invalid Result Content (rcn) value");
            else
                o2pt->rcn_explicit = true;
            cJSON_DeleteItemFromObject(qs, "rcn");
        }
        o2pt->fc = qs;
    }

    route(o2pt);

    http_respond_to_client(o2pt, slotno);
    free_o2pt(o2pt);
}

void set_header(char *key, char *value, char *response_headers, size_t cap)
{
    if (!key || !value || !response_headers || cap == 0)
        return;

    size_t len = strlen(response_headers);
    if (len + 1 >= cap)
        return;

    // a header that would not fit is dropped whole, never emitted truncated
    int n = snprintf(response_headers + len, cap - len, "%s: %s\r\n", key, value);
    if (n < 0 || (size_t)n >= cap - len)
    {
        response_headers[len] = '\0';
        logger("HTTP", LOG_LEVEL_ERROR, "response header '%s' dropped: no room", key);
    }

    return;
}

void normalize_payload(char *body)
{
    if (!body)
        return;

    // strlen() in the loop condition made this quadratic: 55ms for a 64KB body
    size_t len = strlen(body);
    size_t index = 0;

    for (size_t i = 0; i < len; i++)
    {
        if (is_json_valid_char(body[i]))
        {
            body[index++] = body[i];
        }
    }

    body[index] = '\0';
}

void http_respond_to_client(oneM2MPrimitive *o2pt, int slotno)
{
    char *status_msg = NULL;
    int status_code = rsc_to_http_status(o2pt->rsc, &status_msg);
    char content_length[64];
    char rsc[64];
    char cnst[32], ot[32];
    char response_headers[2048] = {'\0'};
    char buf[BUF_SIZE];
    char *pc = NULL;
    memset(buf, 0, BUF_SIZE);
    if (o2pt->response_pc)
    {
        pc = cJSON_PrintUnformatted(o2pt->response_pc);
    }


    sprintf(content_length, "%ld", pc ? strlen(pc) : 0);
    sprintf(rsc, "%d", o2pt->rsc);
    if (o2pt->op == OP_CREATE && o2pt->response_pc) {
        char *content_location = NULL;
        cJSON *uri_item = cJSON_GetObjectItem(o2pt->response_pc, "m2m:uri");
        if(!uri_item && o2pt->response_pc->child) {
            uri_item = cJSON_GetObjectItem(o2pt->response_pc->child, "uri");
        }
        if (uri_item && uri_item->valuestring) {
            content_location = uri_item->valuestring;
        }
        if (content_location) {
            set_header("Content-Location", content_location, response_headers, sizeof(response_headers));
        }
    }
    if (o2pt->response_pc) {
        set_header("Content-Length", content_length, response_headers, sizeof(response_headers));
    }

    set_header("X-M2M-RSC", rsc, response_headers, sizeof(response_headers));
    if (o2pt->rvi != RVI_NONE)
    {
        set_header("X-M2M-RVI", from_rvi(o2pt->rvi), response_headers, sizeof(response_headers));
    }
    set_header("X-M2M-RI", o2pt->rqi, response_headers, sizeof(response_headers));

    if (o2pt->cnst > 0)
    {
        sprintf(cnst, "%d", o2pt->cnst);
        set_header("X-M2M-CTS", cnst, response_headers, sizeof(response_headers));
    }

    if (o2pt->cnot > 0)
    {
        sprintf(ot, "%d", o2pt->cnot);
        set_header("X-M2M-CTO", ot, response_headers, sizeof(response_headers));
    }

    // sprintf(buf, "%s %d %s\r\n%s%s\r\n", HTTP_PROTOCOL_VERSION, status_code, status_msg, DEFAULT_RESPONSE_HEADERS, response_headers);
    // if (pc)
    // {
    //     strncat(buf, pc, BUF_SIZE - strlen(buf) - 1);
    //     strncat(buf, "\r\n", BUF_SIZE - strlen(buf) - 1);
    // }
    // logger("HTTP", LOG_LEVEL_DEBUG, "Response: \n%s", buf);

    // write(clients[slotno], buf, strlen(buf));

    sprintf(buf, "%s %d %s\r\n%s%s\r\n", HTTP_PROTOCOL_VERSION, status_code, status_msg, DEFAULT_RESPONSE_HEADERS, response_headers);
    logger("HTTP", LOG_LEVEL_DEBUG, "Response Header: \n%s", buf);

    write(clients[slotno], buf, strlen(buf));

    if (pc)
    {
        logger("HTTP", LOG_LEVEL_DEBUG, "Response Body: \n%s", pc);
        write(clients[slotno], pc, strlen(pc));
        write(clients[slotno], "\r\n", 2);
    }

    if (pc)
    {
        free(pc);
        pc = NULL;
    }
}

int http_notify(oneM2MPrimitive *o2pt, char *host, int port, NotiTarget *nt)
{
    int rsc = 0;
    logger("HTTP", LOG_LEVEL_DEBUG, "http_notify %s:%d", host, port);
    HTTPRequest *req = (HTTPRequest *)calloc(1, sizeof(HTTPRequest));
    HTTPResponse *res = (HTTPResponse *)calloc(1, sizeof(HTTPResponse));
    req->method = op_to_method(o2pt->op);
    req->payload = strdup(nt->noti_json);
    req->payload_size = strlen(req->payload);
    if (nt && strlen(nt->target) > 0)
    {
        req->uri = strdup(nt->target);
    }
    else
    {
        req->uri = strdup(o2pt->to);
    }
    req->headers = calloc(1, sizeof(header_t));
    add_header("X-M2M-Origin", "/" CSE_BASE_RI, req->headers);
    add_header("X-M2M-RVI", from_rvi(CSE_RVI), req->headers);
    add_header("Content-Type", "application/json", req->headers);
    add_header("X-M2M-RI", o2pt->rqi, req->headers);
    if (nt->prot == PROT_HTTPS)
        send_https_request(host, port, req, res);
    else
        send_http_request(host, port, req, res);
    logger("HTTP", LOG_LEVEL_DEBUG, "http_notify response: %d", res->status_code);
    char *ptr = search_header(res->headers, "x-m2m-rsc");
    if (ptr)
    {
        rsc = atoi(ptr);
        logger("HTTP", LOG_LEVEL_DEBUG, "value of http_notify rsc: %d", rsc);
    }
    else if (res->status_code >= 200 && res->status_code < 300)
    {
        rsc = RSC_OK;
    }
    else
    {
        rsc = RSC_BAD_REQUEST;
    }
    free_HTTPRequest(req);
    free_HTTPResponse(res);
    logger("HTTP", LOG_LEVEL_DEBUG, "http_notify vrq response: %d", rsc);
    return rsc;
}

static int append_query_parameter(char **query, const char *key, const char *value)
{
    if (!query || !key || !value)
        return -1;

    size_t current_len = *query ? strlen(*query) : 0;
    size_t append_len = (current_len ? 1 : 0) + strlen(key) + 1 + strlen(value);
    char *resized = realloc(*query, current_len + append_len + 1);
    if (!resized)
        return -1;

    if (current_len == 0)
        resized[0] = '\0';

    snprintf(resized + current_len, append_len + 1, "%s%s=%s",
             current_len ? "&" : "", key, value);
    *query = resized;
    return 0;
}

void http_forwarding(oneM2MPrimitive *o2pt, char *host, int port)
{
    logger("HTTP", LOG_LEVEL_DEBUG, "http_forwarding %s:%d", host, port);
    struct sockaddr_in serv_addr;

    int rcvd = 0;
    char buffer[BUF_SIZE];
    HTTPRequest *req = (HTTPRequest *)calloc(sizeof(HTTPRequest), 1);
    HTTPResponse *res = (HTTPResponse *)calloc(sizeof(HTTPResponse), 1);

    ResourceAddressingType rat = checkResourceAddressingType(o2pt->to);

    req->method = strdup(op_to_method(o2pt->op)); 
    logger("HTTP", LOG_LEVEL_DEBUG, "http_forwarding method: %s", req->method);
    req->uri = calloc(1, sizeof(char) * (strlen(o2pt->to) + 5));
    req->uri[0] = '/';
    if (rat == SP_RELATIVE)
        req->uri[1] = '~';
    else if (rat == ABSOLUTE)
        req->uri[1] = '_';
    // TS-0009 6.2.2.1: for ABSOLUTE, the *first* '/' of o2pt->to is
    // replaced by "/_", not prefixed. Without the +1 here, ABSOLUTE
    // requests end up with one extra '/' (e.g. "/_//sp/csi") and the
    // receiving CSE rejects them ("Too many / in front of ID").
    strcat(req->uri, (rat == ABSOLUTE) ? (o2pt->to + 1) : o2pt->to);
    req->headers = (header_t *)calloc(sizeof(header_t), 1);
    add_header("X-M2M-Origin", o2pt->fr, req->headers);
    add_header("X-M2M-RVI", from_rvi(CSE_RVI), req->headers);
    add_header("X-M2M-RI", o2pt->rqi, req->headers);

    if (o2pt->fc)
    {
        req->qs = fc_to_qs(o2pt->fc);
    }

    if (o2pt->rcn_explicit)
    {
        char rcn[16];
        snprintf(rcn, sizeof(rcn), "%d", o2pt->rcn);
        if (append_query_parameter(&req->qs, "rcn", rcn) != 0)
        {
            logger("HTTP", LOG_LEVEL_ERROR, "Failed to preserve rcn while forwarding");
            o2pt->rsc = RSC_INTERNAL_SERVER_ERROR;
            free_HTTPRequest(req);
            free_HTTPResponse(res);
            return;
        }
    }

    if (o2pt->ty > 0 && o2pt->op == OP_CREATE)
    {
        sprintf(buffer, "application/json;ty=%d", o2pt->ty);
        add_header("Content-Type", buffer, req->headers);
    }
    else
    {
        add_header("Content-Type", "application/json", req->headers);
    }
    if (o2pt->request_pc)
    {
        req->payload = cJSON_PrintUnformatted(o2pt->request_pc);
        req->payload_size = strlen(req->payload);
    }
    else
    {
        req->payload = NULL;
        req->payload_size = 0;
    }

    logger("HTTP", LOG_LEVEL_DEBUG,
           "\x1b[35m[FWD >>] %s http://%s:%d%s%s%s  Origin:%s RI:%s ty=%d\x1b[0m\n%s",
           req->method, host, port, req->uri,
           req->qs ? "?" : "", req->qs ? req->qs : "",
           o2pt->fr ? o2pt->fr : "-", o2pt->rqi ? o2pt->rqi : "-",
           o2pt->ty,
           req->payload ? req->payload : "(no body)");

    send_http_request(host, port, req, res);

    char *rsc = search_header(res->headers, "x-m2m-rsc");

    logger("HTTP", LOG_LEVEL_DEBUG,
           "\x1b[35m[FWD <<] %s http://%s:%d%s  http=%d rsc=%s\x1b[0m\n%s",
           req->method, host, port, req->uri,
           res->status_code,
           rsc ? rsc : "-",
           res->payload ? res->payload : "(no body)");

    if (rsc)
        o2pt->rsc = atoi(rsc);
    else
        o2pt->rsc = RSC_TARGET_NOT_REACHABLE;

    if (res->payload)
        o2pt->response_pc = cJSON_Parse(res->payload);

    free_HTTPRequest(req);
    free_HTTPResponse(res);
    return;
}

/**
 * @brief Parse an HTTP header block from the current strtok_r position.
 *
 * Every token is checked for NULL and no byte past @p packet_end is read, so a
 * truncated or malformed message block cannot walk off the buffer.
 *
 * @return pointer into the packet where the payload begins, or NULL if none.
 */
static char *parse_header_block(header_t *h, char **savePtr, char *packet_end)
{
    while (h)
    {
        char *key = strtok_r(NULL, "\r\n: \t", savePtr);
        if (!key)
            break;

        char *val = strtok_r(NULL, "\r\n", savePtr);
        if (!val)
            break;

        while (*val == ' ')
            val++;

        h->name = strdup(key);
        h->value = strdup(val);
        headerToLowercase(h->name);

        // the blank line closing the header block sits just past this value
        char *t = val + strlen(val);
        if (t + 3 >= packet_end)
            break;
        if (t[2] == '\r' && t[3] == '\n')
            break;

        h->next = (header_t *)calloc(1, sizeof(header_t));
        h = h->next;
    }

    char *t = strtok_r(NULL, "\n", savePtr);
    if (!t)
        return NULL;
    if (t[0] == '\r')
    {
        if (t + 2 >= packet_end)
            return NULL;
        t += 2;
    }
    return t;
}

bool parse_http_request(HTTPRequest *req, char *packet, size_t len)
{
    char *savePtr = NULL;
    char *ptr = NULL;
    char *packet_end = packet + len;

    char *method = strtok_r(packet, " \t\r\n", &savePtr);
    char *uri = strtok_r(NULL, " \t", &savePtr);
    char *prot = strtok_r(NULL, " \t\r\n", &savePtr);

    if (!method || !uri)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "malformed request line");
        return false;
    }

    req->method = op_to_method(http_parse_operation(method));
    req->uri = strdup(uri);
    req->prot = prot ? strdup(prot) : strdup(HTTP_PROTOCOL_VERSION);

    uri_unescape(req->uri);

    logger("HTTP", LOG_LEVEL_DEBUG, "\x1b[36m[%s] %s\x1b[0m", req->method, req->uri);
    if ((ptr = strchr(req->uri, '?')))
    {
        req->qs = strdup(ptr + 1);
        *ptr = '\0';
    }
    else
    {
        req->qs = NULL;
    }

    req->headers = (header_t *)calloc(1, sizeof(header_t));

    char *t = parse_header_block(req->headers, &savePtr, packet_end);
    char *t2 = search_header(req->headers, "content-length");
    if (t)
        req->payload = strdup(t);
    req->payload_size = t2 ? atol(t2) : 0;

    return true;
}

bool parse_http_response(HTTPResponse *res, char *packet, size_t len)
{
    char *savePtr = NULL;
    char *packet_end = packet + len;

    char *protocol = strtok_r(packet, " ", &savePtr);
    char *status = strtok_r(NULL, "\r\n", &savePtr);

    if (!protocol || !status)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "malformed response status line");
        return false;
    }

    res->protocol = strdup(protocol);
    res->status_code = atoi(status);

    res->headers = (header_t *)calloc(1, sizeof(header_t));

    char *t = parse_header_block(res->headers, &savePtr, packet_end);
    char *t2 = search_header(res->headers, "content-length");
    if (t)
        res->payload = strdup(t);
    res->payload_size = t2 ? atol(t2) : 0;

    return true;
}

static SSL_CTX *https_client_ctx(void)
{
    static SSL_CTX *ctx = NULL;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

    pthread_mutex_lock(&lock);
    if (!ctx)
    {
        ctx = SSL_CTX_new(TLS_client_method());
        if (ctx)
        {
            SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
            if (HTTPS_VERIFY_PEER)
            {
                SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
                SSL_CTX_set_default_verify_paths(ctx);
            }
            else
            {
                SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return ctx;
}

static SSL *https_connect(int sock, const char *host)
{
    SSL_CTX *ctx = https_client_ctx();
    if (!ctx)
        return NULL;

    SSL *ssl = SSL_new(ctx);
    if (!ssl)
        return NULL;

    struct in_addr addr4;
    struct in6_addr addr6;
    bool is_ip = inet_pton(AF_INET, host, &addr4) == 1 || inet_pton(AF_INET6, host, &addr6) == 1;
    if (!is_ip)
        SSL_set_tlsext_host_name(ssl, host);
    if (HTTPS_VERIFY_PEER)
    {
        if (is_ip)
            X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host);
        else
            SSL_set1_host(ssl, host);
    }

    SSL_set_fd(ssl, sock);
    if (SSL_connect(ssl) != 1)
    {
        unsigned long err = ERR_get_error();
        long verify = SSL_get_verify_result(ssl);
        logger("HTTP", LOG_LEVEL_ERROR, "TLS handshake failed for host %s: %s", host,
               verify != X509_V_OK ? X509_verify_cert_error_string(verify) : (err ? ERR_reason_error_string(err) : "connection error"));
        ERR_clear_error();
        SSL_free(ssl);
        return NULL;
    }
    return ssl;
}

static ssize_t client_recv(int sock, SSL *ssl, char *dst, size_t len)
{
    if (ssl)
        return SSL_read(ssl, dst, (int)len);
    return recv(sock, dst, len, 0);
}

static int send_request(char *host, int port, bool use_tls, HTTPRequest *req, HTTPResponse *res)
{
    struct sockaddr_in serv_addr;
    SSL *ssl = NULL;
    char *bs = "";
    memset(&serv_addr, 0, sizeof(serv_addr));
    int sock = socket(PF_INET, SOCK_STREAM, 0);
    int rcvd = 0;
    struct timeval tv;
    tv.tv_sec = SOCKET_TIMEOUT;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (char *)&tv, sizeof(tv));

    if (sock == -1)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "socket error");
        if (res)
            res->status_code = 500;
        return 500;
    }
    {
        struct addrinfo hints, *result;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%d", port);
        const char *resolve_host = (strcmp(host, "localhost") == 0) ? "127.0.0.1" : host;
        if (getaddrinfo(resolve_host, port_str, &hints, &result) != 0 || !result)
        {
            logger("HTTP", LOG_LEVEL_ERROR, "getaddrinfo error for host: %s", host);
            if (res) res->status_code = 504;
            close(sock);
            return 504;
        }
        memcpy(&serv_addr, result->ai_addr, result->ai_addrlen);
        freeaddrinfo(result);
    }
    if (connect(sock, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) == -1)
    {
        logger("HTTP", LOG_LEVEL_ERROR, "connect error");
        if (res)
            res->status_code = 504;
        close(sock);
        return 504;
    }
    if (use_tls)
    {
        ssl = https_connect(sock, host);
        if (!ssl)
        {
            if (res)
                res->status_code = 504;
            close(sock);
            return 504;
        }
    }

    char header[2048] = {'\0'};
    char buffer[BUF_SIZE] = {0};

    sprintf(buffer, "%s:%d", host, port);
    set_header("Host", buffer, header, sizeof(header));
    header_t *h = req->headers;
    while (h)
    {
        set_header(h->name, h->value, header, sizeof(header));
        h = h->next;
    }
    char contentSize[32] = {0};
    if (req->payload_size > 0)
    {
        sprintf(contentSize, "%d", req->payload_size);
        set_header("Content-Length", contentSize, header, sizeof(header));
    }
    if (req->qs == NULL)
        req->qs = bs;
    sprintf(buffer, "%s %s%s%s %s\r\n%s\r\n", req->method, req->uri, strlen(req->qs) > 0 ? "?" : "", req->qs, HTTP_PROTOCOL_VERSION, header);
    if (req->payload)
    {
        strcat(buffer, req->payload);
        // strcat(buffer, "\r\n");
    }

    if (req->qs == bs)
        req->qs = NULL;

    if (ssl)
        SSL_write(ssl, buffer, strlen(buffer));
    else
        send(sock, buffer, strlen(buffer), 0);
    if (res == NULL)
    {
        if (ssl)
        {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        close(sock);
        return 200;
    }

    memset(buffer, 0, BUF_SIZE);

    long deadline = now_ms() + SOCKET_TIMEOUT * 1000L;
    size_t total = 0;
    char *hdr_end = NULL;

    // the response may span several segments, same as a request
    while (total < BUF_SIZE - 1 && now_ms() < deadline)
    {
        ssize_t n = client_recv(sock, ssl, buffer + total, BUF_SIZE - 1 - total);
        if (n <= 0)
            break;
        total += (size_t)n;
        buffer[total] = '\0';
        if ((hdr_end = strstr(buffer, "\r\n\r\n")))
            break;
    }

    if (total == 0)
    { // nothing arrived, or the peer closed on us
        logger("HTTP", LOG_LEVEL_ERROR, "no response from %s:%d", host, port);
        res->status_code = 500;
        if (ssl)
        {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        close(sock);
        return 500;
    }

    buffer[total] = '\0';
    if (!parse_http_response(res, buffer, total))
    {
        res->status_code = 500;
        if (ssl)
        {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        close(sock);
        return 500;
    }

    if (res->payload_size > 0 && res->payload_size <= MAX_PAYLOAD_SIZE && hdr_end)
    {
        size_t want = (size_t)res->payload_size;
        size_t have = total - (size_t)(hdr_end + 4 - buffer);
        if (have > want)
            have = want;

        char *body = calloc(want + 1, sizeof(char));
        if (body)
        {
            memcpy(body, hdr_end + 4, have);
            while (have < want && now_ms() < deadline)
            {
                ssize_t n = client_recv(sock, ssl, body + have, want - have);
                if (n <= 0)
                    break;
                have += (size_t)n;
            }
            body[have] = '\0';
            if (have < want)
                logger("HTTP", LOG_LEVEL_ERROR, "response payload truncated: %zu of %zu bytes", have, want);
            free(res->payload);
            res->payload = body;
        }
    }

    if (res->payload)
        normalize_payload(res->payload);

    if (ssl)
    {
        SSL_shutdown(ssl);
        SSL_free(ssl);
    }
    close(sock);
    return res->status_code ? res->status_code : 0;
}

int send_http_request(char *host, int port, HTTPRequest *req, HTTPResponse *res)
{
    return send_request(host, port, false, req, res);
}

int send_https_request(char *host, int port, HTTPRequest *req, HTTPResponse *res)
{
    return send_request(host, port, true, req, res);
}

char *op_to_method(Operation op)
{
    char *method = NULL;
    switch (op)
    {
    case OP_CREATE:
    case OP_NOTIFY:
        method = "POST";
        break;
    case OP_UPDATE:
        method = "PUT";
        break;
    case OP_DELETE:
        method = "DELETE";
        break;
    case OP_RETRIEVE:
    case OP_DISCOVERY:
        method = "GET";
        break;
    case OP_OPTIONS:
        method = "OPTIONS";
        break;
    }
    return method;
}

void add_header(char *key, char *value, header_t *header)
{
    if (!value)
        return;
    if (!header)
        return;
    header_t *h = header;
    while (h->next)
        h = h->next;
    h->next = (header_t *)calloc(sizeof(header_t), 1);
    h->next->name = strdup(key);
    h->next->value = strdup(value);
    h->next->next = NULL;
}

void free_HTTPRequest(HTTPRequest *req)
{
    header_t *h = req->headers;
    header_t *tmp;
    if (req->uri)
        free(req->uri);
    if (req->prot)
        free(req->prot);
    if (req->payload)
        free(req->payload);
    if (req->qs)
        free(req->qs);

    while (h)
    {
        tmp = h;
        h = h->next;
        free(tmp->name);
        free(tmp->value);
        free(tmp);
    }
    free(req);
}

void free_HTTPResponse(HTTPResponse *res)
{
    header_t *h = res->headers;
    header_t *tmp;
    if (res->protocol)
        free(res->protocol);
    if (res->status_msg)
        free(res->status_msg);
    if (res->payload)
        free(res->payload);

    while (h)
    {
        tmp = h;
        h = h->next;
        free(tmp->name);
        free(tmp->value);
        free(tmp);
    }
    free(res);
}

void headerToLowercase(char *header)
{
    for (int i = 0; header[i]; i++)
    {
        header[i] = tolower(header[i]);
    }
}
