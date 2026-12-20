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
