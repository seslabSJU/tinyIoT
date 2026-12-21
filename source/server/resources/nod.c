#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "../onem2m.h"
#include "../util.h"
#include "../dbmanager.h"
#include "../config.h"

#define NTY_UNSPECIFIED 0
#define NTY_NODN 5

static const char *NOD_NP_CREATE[] = {"ty", "ri", "pi", "ct", "lt", "uri", "memberOf", NULL};
static const char *NOD_NP_UPDATE[] = {"ty", "ri", "pi", "ct", "lt", "uri", "memberOf", "rn", NULL};
static const char *NOD_STRINGS[] = {"ni", "hcl", "mgca", "cstn", NULL};
static const char *NOD_LINK_LISTS[] = {"hael", "hsl", NULL};

static int nod_error(oneM2MPrimitive *o2pt, const char *attr, const char *reason)
{
    char msg[128] = {0};
    snprintf(msg, sizeof(msg), "attribute `%s` %s", attr, reason);
    return handle_error(o2pt, RSC_BAD_REQUEST, msg);
}

static bool is_nod_rn_valid(const char *rn)
{
    if (!rn || !rn[0])
        return false;
    for (const char *p = rn; *p; p++)
    {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '.' && *p != '_')
            return false;
    }
    return true;
}

static int validate_nod(oneM2MPrimitive *o2pt, cJSON *nod, Operation op)
{
    cJSON *pjson = NULL;

    if (!nod)
    {
        return handle_error(o2pt, RSC_BAD_REQUEST, "insufficient mandatory attribute(s)");
    }

    const char **np = (op == OP_CREATE) ? NOD_NP_CREATE : NOD_NP_UPDATE;
    for (int i = 0; np[i]; i++)
    {
        if (cJSON_GetObjectItem(nod, np[i]))
        {
            return nod_error(o2pt, np[i], "is not permitted in the request");
        }
    }

    if (op == OP_CREATE)
    {
        cJSON_ArrayForEach(pjson, nod)
        {
            if (cJSON_IsNull(pjson))
            {
                return nod_error(o2pt, pjson->string, "is null");
            }
        }
    }

    char *ma_error = NULL;
    int rsc = validate_mandatory_attrs(RT_NOD, nod, op, &ma_error);
    if (rsc != RSC_OK)
    {
        return handle_error(o2pt, rsc, ma_error);
    }

    pjson = cJSON_GetObjectItem(nod, "rn");
    if (pjson && !is_nod_rn_valid(pjson->valuestring))
    {
        return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `rn` is invalid");
    }

    pjson = cJSON_GetObjectItem(nod, "acpi");
    if (pjson)
    {
        if (op == OP_UPDATE && cJSON_GetArraySize(nod) > 1)
        {
            return handle_error(o2pt, RSC_BAD_REQUEST, "only attribute `acpi` is allowed when updating `acpi`");
        }
        rsc = validate_acpi(o2pt, pjson, op);
        if (rsc != RSC_OK)
            return rsc;
    }

    for (int i = 0; NOD_STRINGS[i]; i++)
    {
        pjson = cJSON_GetObjectItem(nod, NOD_STRINGS[i]);
        if (!pjson || cJSON_IsNull(pjson))
            continue;
        if (!cJSON_IsString(pjson) || is_blank_string(pjson->valuestring))
        {
            return nod_error(o2pt, NOD_STRINGS[i], "is invalid");
        }
    }

    for (int i = 0; NOD_LINK_LISTS[i]; i++)
    {
        cJSON *item = NULL;
        pjson = cJSON_GetObjectItem(nod, NOD_LINK_LISTS[i]);
        if (!pjson || cJSON_IsNull(pjson))
            continue;
        if (!cJSON_IsArray(pjson) || cJSON_GetArraySize(pjson) == 0)
        {
            return nod_error(o2pt, NOD_LINK_LISTS[i], "is empty");
        }
        cJSON_ArrayForEach(item, pjson)
        {
            if (!cJSON_IsString(item) || is_blank_string(item->valuestring))
            {
                return nod_error(o2pt, NOD_LINK_LISTS[i], "is invalid");
            }
        }
    }

    pjson = cJSON_GetObjectItem(nod, "nty");
    if (pjson && !cJSON_IsNull(pjson))
    {
        if (!cJSON_IsNumber(pjson) || pjson->valuedouble != (double)pjson->valueint ||
            pjson->valueint < NTY_UNSPECIFIED || pjson->valueint > NTY_NODN)
        {
            return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `nty` is invalid");
        }
    }

    return RSC_OK;
}

int create_nod(oneM2MPrimitive *o2pt, RTNode *parent_rtnode)
{
    cJSON *root = cJSON_Duplicate(o2pt->request_pc, 1);
    cJSON *nod = cJSON_GetObjectItem(root, "m2m:nod");

    int rsc = validate_nod(o2pt, nod, OP_CREATE);
    if (rsc != RSC_OK)
    {
        cJSON_Delete(root);
        return rsc;
    }

    add_general_attribute(nod, parent_rtnode, RT_NOD);

    if (!cJSON_GetObjectItem(nod, "nty"))
    {
        cJSON_AddNumberToObject(nod, "nty", NTY_UNSPECIFIED);
    }

    o2pt->rsc = RSC_CREATED;

    char *uri = malloc(MAX_URI_SIZE);
    snprintf(uri, MAX_URI_SIZE, "%s/%s", get_uri_rtnode(parent_rtnode), cJSON_GetObjectItem(nod, "rn")->valuestring);

    int result = db_store_resource(nod, uri);
    free(uri);
    if (result != 1)
    {
        handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "DB store fail");
        cJSON_Delete(root);
        return o2pt->rsc;
    }

    RTNode *child_rtnode = create_rtnode(nod, RT_NOD);
    add_child_resource_tree(parent_rtnode, child_rtnode);
    make_response_body(o2pt, child_rtnode);

    cJSON_DetachItemFromObject(root, "m2m:nod");
    cJSON_Delete(root);

    return RSC_CREATED;
}

int update_nod(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
    cJSON *m2m_nod = cJSON_GetObjectItem(o2pt->request_pc, "m2m:nod");

    int rsc = validate_nod(o2pt, m2m_nod, OP_UPDATE);
    if (rsc != RSC_OK)
        return rsc;

    cJSON *nty = cJSON_GetObjectItem(m2m_nod, "nty");
    if (nty && cJSON_IsNull(nty))
    {
        cJSON_DeleteItemFromObject(m2m_nod, "nty");
    }
    else
    {
        nty = NULL;
    }
    int requested = cJSON_GetArraySize(m2m_nod);
    if (nty)
    {
        cJSON_AddNumberToObject(m2m_nod, "nty", NTY_UNSPECIFIED);
    }

    char *lt = get_local_time(0);
    cJSON_AddStringToObject(m2m_nod, "lt", lt);
    free(lt);

    if (db_update_resource(m2m_nod, cJSON_GetObjectItem(target_rtnode->obj, "ri")->valuestring, RT_NOD) != 1)
    {
        return handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "DB update fail");
    }

    update_resource(target_rtnode->obj, m2m_nod);

    for (int i = 0; i < requested; i++)
    {
        cJSON_DeleteItemFromArray(m2m_nod, 0);
    }

    make_response_body(o2pt, target_rtnode);
    o2pt->rsc = RSC_UPDATED;
    return RSC_UPDATED;
}

static RTNode *find_linked_rtnode(const char *id, ResourceType ty)
{
    if (!id || id[0] == '\0')
    {
        return NULL;
    }

    char *addr = strdup(id);
    RTNode *rtnode = find_rtnode(addr);
    free(addr);

    if (!rtnode)
    {
        return NULL;
    }
    if (rtnode->ty == ty && rtnode->obj)
    {
        return rtnode;
    }

    bool detached = rtnode->parent && rtnode->parent->child != rtnode && !rtnode->sibling_left;
    if ((rtnode->ty == RT_CIN && rtnode->rn && strcmp(rtnode->rn, "la")) ||
        ((rtnode->ty == RT_FCIN || rtnode->ty == RT_TSI) && detached))
    {
        free_rtnode(rtnode);
    }
    return NULL;
}

static RTNode *find_nod_rtnode(const char *nl)
{
    return find_linked_rtnode(nl, RT_NOD);
}

static void store_nod_hael(RTNode *nod_rtnode)
{
    cJSON *update = cJSON_CreateObject();
    cJSON *hael = cJSON_GetObjectItem(nod_rtnode->obj, "hael");

    cJSON_AddItemToObject(update, "hael", hael ? cJSON_Duplicate(hael, true) : cJSON_CreateNull());
    db_update_resource(update, get_ri_rtnode(nod_rtnode), RT_NOD);
    cJSON_Delete(update);
}

static int find_hael_index(cJSON *hael, const char *ae_ri)
{
    cJSON *item = NULL;
    int idx = 0;

    cJSON_ArrayForEach(item, hael)
    {
        if (cJSON_IsString(item) && strcmp(item->valuestring, ae_ri) == 0)
        {
            return idx;
        }
        idx++;
    }
    return -1;
}

void link_ae_to_nod(const char *nl, const char *ae_ri)
{
    RTNode *nod_rtnode = find_nod_rtnode(nl);
    if (!nod_rtnode || !ae_ri)
    {
        return;
    }

    cJSON *hael = cJSON_GetObjectItem(nod_rtnode->obj, "hael");
    if (hael && !cJSON_IsArray(hael))
    {
        return;
    }
    if (!hael)
    {
        hael = cJSON_CreateArray();
        cJSON_AddItemToObject(nod_rtnode->obj, "hael", hael);
    }
    else if (find_hael_index(hael, ae_ri) >= 0)
    {
        return;
    }

    cJSON_AddItemToArray(hael, cJSON_CreateString(ae_ri));
    store_nod_hael(nod_rtnode);
}

void unlink_ae_from_nod(const char *nl, const char *ae_ri)
{
    RTNode *nod_rtnode = find_nod_rtnode(nl);
    if (!nod_rtnode || !ae_ri)
    {
        return;
    }

    cJSON *hael = cJSON_GetObjectItem(nod_rtnode->obj, "hael");
    if (!cJSON_IsArray(hael))
    {
        return;
    }

    int idx = find_hael_index(hael, ae_ri);
    if (idx < 0)
    {
        return;
    }

    cJSON_DeleteItemFromArray(hael, idx);
    if (cJSON_GetArraySize(hael) == 0)
    {
        cJSON_DeleteItemFromObject(nod_rtnode->obj, "hael");
    }
    store_nod_hael(nod_rtnode);
}

void unlink_nod_from_aes(RTNode *nod_rtnode)
{
    if (!nod_rtnode || !nod_rtnode->obj)
    {
        return;
    }

    cJSON *hael = cJSON_GetObjectItem(nod_rtnode->obj, "hael");
    cJSON *item = NULL;
    if (!cJSON_IsArray(hael))
    {
        return;
    }

    cJSON_ArrayForEach(item, hael)
    {
        if (!cJSON_IsString(item))
        {
            continue;
        }

        RTNode *ae_rtnode = find_linked_rtnode(item->valuestring, RT_AE);
        if (!ae_rtnode)
        {
            continue;
        }

        cJSON *nl = cJSON_GetObjectItem(ae_rtnode->obj, "nl");
        if (!cJSON_IsString(nl) || find_nod_rtnode(nl->valuestring) != nod_rtnode)
        {
            continue;
        }

        cJSON *update = cJSON_CreateObject();
        cJSON_AddItemToObject(update, "nl", cJSON_CreateNull());
        cJSON_DeleteItemFromObject(ae_rtnode->obj, "nl");
        db_update_resource(update, get_ri_rtnode(ae_rtnode), RT_AE);
        cJSON_Delete(update);
    }
}
