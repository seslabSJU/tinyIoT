#include <stdlib.h>
#include "../onem2m.h"
#include "../logger.h"
#include "../util.h"
#include "../dbmanager.h"
#include "../config.h"
#include "../jsonparser.h"

extern ResourceTree *rt;
extern cJSON *ATTRIBUTES;

int create_ae(oneM2MPrimitive *o2pt, RTNode *parent_rtnode)
{
    int e = check_aei_duplicate(o2pt, parent_rtnode);
    if (e != -1)
        e = check_aei_invalid(o2pt);
    if (e != -1)
        e = check_rn_invalid(o2pt, RT_AE);
    if (e == -1)
        return o2pt->rsc;

    cJSON *root = cJSON_Duplicate(o2pt->request_pc, 1);
    cJSON *ae = cJSON_GetObjectItem(root, "m2m:ae");

    add_general_attribute(ae, parent_rtnode, RT_AE);
    int rsc = validate_ae(o2pt, ae, OP_CREATE);

    if (o2pt->fr && o2pt->fr[0] == 'C')
    {
        if (strlen(o2pt->fr) > 1)
        {
            cJSON *ri = cJSON_GetObjectItem(ae, "ri");
            cJSON_SetValuestring(ri, o2pt->fr);
        }
    }
    else if (o2pt->fr && o2pt->fr[0] == 'S')
    {
        if (strlen(o2pt->fr) > 1)
        {
            cJSON_ReplaceItemInObject(ae, "ri", cJSON_CreateString(o2pt->fr));
        }
        else
        {
            cJSON *ri = cJSON_GetObjectItem(ae, "ri");
            ri->valuestring[0] = 'S';
        }
    }
    else
    {
        o2pt->fr = strdup(cJSON_GetObjectItem(ae, "ri")->valuestring);
    }
    cJSON_AddStringToObject(ae, "aei", cJSON_GetObjectItem(ae, "ri")->valuestring);

    if (rsc != RSC_OK)
    {
        cJSON_Delete(root);
        return rsc;
    }
    if (SERVER_TYPE == MN_CSE || SERVER_TYPE == ASN_CSE)
    {
        if (!strcmp(o2pt->fr, "/S") && rt->registrar_csr)
        {
            cJSON *reg_csi = cJSON_GetObjectItem(rt->registrar_csr->obj, "csi");
            cJSON *ae_at = cJSON_GetObjectItem(ae, "at");
            if (reg_csi && ae_at)
                cJSON_AddItemToArray(ae_at, cJSON_CreateString(reg_csi->valuestring));
        }
    }
    cJSON *final_at = cJSON_CreateArray();
    if (handle_annc_create(o2pt, parent_rtnode, ae, cJSON_GetObjectItem(ae, "at"), final_at) == -1)
    {
        cJSON_Delete(root);
        cJSON_Delete(final_at);
        return handle_error(o2pt, RSC_BAD_REQUEST, "invalid attribute in `aa`");
    }

    if (cJSON_GetArraySize(final_at) > 0)
    {
        cJSON_DeleteItemFromObject(ae, "at");
        cJSON_AddItemToObject(ae, "at", final_at);
    }
    else
    {
        cJSON_Delete(final_at);
        cJSON_DeleteItemFromObject(ae, "at");
    }

    // Add uri attribute
    char *ptr = malloc(1024);
    cJSON *rn = cJSON_GetObjectItem(ae, "rn");
    sprintf(ptr, "%s/%s", get_uri_rtnode(parent_rtnode), rn->valuestring);
    // Save to DB
    int result = db_store_resource(ae, ptr);

    if (result != 1)
    {
        handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "DB store fail");
        cJSON_Delete(root);
        free(ptr);
        ptr = NULL;
        return RSC_INTERNAL_SERVER_ERROR;
    }

    free(ptr);
    ptr = NULL;

    // Add to resource tree
    RTNode *child_rtnode = create_rtnode(ae, RT_AE);
    add_child_resource_tree(parent_rtnode, child_rtnode);

    cJSON *nl = cJSON_GetObjectItem(ae, "nl");
    if (cJSON_IsString(nl))
    {
        link_ae_to_nod(nl->valuestring, get_ri_rtnode(child_rtnode));
    }

    make_response_body(o2pt, child_rtnode);

    cJSON_DetachItemFromObject(root, "m2m:ae");
    cJSON_Delete(root);

    return o2pt->rsc = RSC_CREATED;
}

int update_ae(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{ // TODO deannounce when at removed
    char invalid_key[][8] = {"ty", "pi", "ri", "rn", "ct"};
    cJSON *m2m_ae = cJSON_GetObjectItem(o2pt->request_pc, "m2m:ae");
    cJSON *pjson = NULL;
    int invalid_key_size = sizeof(invalid_key) / (8 * sizeof(char));

    int updateAttrCnt = cJSON_GetArraySize(m2m_ae);

    for (int i = 0; i < invalid_key_size; i++)
    {
        if (cJSON_GetObjectItem(m2m_ae, invalid_key[i]))
        {
            handle_error(o2pt, RSC_BAD_REQUEST, "unsupported attribute on update");
            return RSC_BAD_REQUEST;
        }
    }

    if (cJSON_GetObjectItem(m2m_ae, "acpi") && cJSON_GetArraySize(m2m_ae) > 1)
    {
        handle_error(o2pt, RSC_BAD_REQUEST, "only `acpi` should be updated");
        return RSC_BAD_REQUEST;
    }

    int result = validate_ae(o2pt, m2m_ae, OP_UPDATE);
    if (result != RSC_OK)
    {
        logger("O2", LOG_LEVEL_ERROR, "validation failed");
        return result;
    }
    process_annc_at_update(o2pt, target_rtnode, m2m_ae);
    cJSON_AddItemToObject(m2m_ae, "lt", cJSON_CreateString(get_local_time(0)));

    bool nl_requested = cJSON_GetObjectItem(m2m_ae, "nl") != NULL;
    char *old_nl = NULL;
    if (nl_requested && cJSON_IsString(pjson = cJSON_GetObjectItem(target_rtnode->obj, "nl")))
    {
        old_nl = strdup(pjson->valuestring);
    }
    pjson = NULL;

    // merge update resource
    update_resource(target_rtnode->obj, m2m_ae);

    // remove acpi if acpi is null
    if ((pjson = cJSON_GetObjectItem(target_rtnode->obj, "acpi")))
    {
        if (pjson->type == cJSON_NULL)
            cJSON_DeleteItemFromObject(target_rtnode->obj, "acpi");
        pjson = NULL;
    }

    result = db_update_resource(m2m_ae, cJSON_GetObjectItem(target_rtnode->obj, "ri")->valuestring, RT_AE);

    if (nl_requested)
    {
        cJSON *cur_nl = cJSON_GetObjectItem(target_rtnode->obj, "nl");
        const char *new_nl = cJSON_IsString(cur_nl) ? cur_nl->valuestring : NULL;
        if ((old_nl == NULL) != (new_nl == NULL) || (old_nl && strcmp(old_nl, new_nl) != 0))
        {
            if (old_nl)
            {
                unlink_ae_from_nod(old_nl, get_ri_rtnode(target_rtnode));
            }
            if (new_nl)
            {
                link_ae_to_nod(new_nl, get_ri_rtnode(target_rtnode));
            }
        }
    }
    free(old_nl);
    for (int i = 0; i < updateAttrCnt; i++)
    {
        cJSON_DeleteItemFromArray(m2m_ae, 0);
    }

    make_response_body(o2pt, target_rtnode);
    o2pt->rsc = RSC_UPDATED;

    return RSC_UPDATED;
}

int validate_ae(oneM2MPrimitive *o2pt, cJSON *ae, Operation op)
{
    extern cJSON *ATTRIBUTES;
    cJSON *pjson = NULL;

    char *ptr = NULL;
    if (!ae)
    {
        if (o2pt->rvi >= RVI_3)
            return handle_error(o2pt, RSC_CONTENTS_UNACCEPTABLE, "insufficient mandatory attribute(s)");
        else
            return handle_error(o2pt, RSC_BAD_REQUEST, "insufficient mandatory attribute(s)");
    }
    if (cJSON_GetObjectItem(ae, "aei"))
    {
        return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `aei` is not allowed");
    }

    {
        char *ma_error = NULL;
        int ma_rsc = validate_mandatory_attrs(RT_AE, ae, op, &ma_error);
        if (ma_rsc != RSC_OK)
        {
            return handle_error(o2pt, ma_rsc, ma_error);
        }
    }

    if (op == OP_CREATE)
    {

        pjson = cJSON_GetObjectItem(ae, "api");
        ptr = pjson->valuestring;
        if (o2pt->rvi <= RVI_3)
        {
            if (ptr[0] != 'R' && ptr[0] != 'N' && ptr[0] != 'r')
            {
                handle_error(o2pt, RSC_BAD_REQUEST, "attribute `api` prefix is invalid");
                return RSC_BAD_REQUEST;
            }
        }
        else if (o2pt->rvi >= RVI_4)
        {
            if (ptr[0] != 'R' && ptr[0] != 'N')
            {
                return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `api` prefix is invalid");
            }
        }
    }

    if ((pjson = cJSON_GetObjectItem(ae, "rn")))
    {
        if (strstr(pjson->valuestring, "/"))
        {
            return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `rn` is invalid");
        }
    }
#if CSE_RVI >= RVI_3
    if (validate_aa(o2pt, ae, RT_AE, NULL) != RSC_OK)
        return o2pt->rsc;
#endif

    if ((pjson = cJSON_GetObjectItem(ae, "at")))
    {
        if (CSE_RVI < RVI_3)
            return handle_error(o2pt, RSC_BAD_REQUEST, "`at` attribute is not supported");
    }

    pjson = cJSON_GetObjectItem(ae, "acpi");
    if (pjson)
    {
        if (op == OP_CREATE)
        {
            if (pjson)
            {
                int result = validate_acpi(o2pt, pjson, op);
                if (result != RSC_OK)
                    return result;
            }
        }
        else if (op == OP_UPDATE)
        {
            int result = validate_acpi(o2pt, pjson, op);
            if (result != RSC_OK)
                return result;
        }

        if (!cJSON_IsNull(pjson) && cJSON_GetArraySize(pjson) == 0)
        {
            return handle_error(o2pt, RSC_BAD_REQUEST, "empty `acpi` is not allowed");
        }
    }

    return RSC_OK;
}

int check_aei_invalid(oneM2MPrimitive *o2pt)
{
    char *aei = o2pt->fr;
    if (!aei || strlen(aei) == 0) {
        return 0;
    }
    
    if (strcmp(aei, CSE_BASE_RI) == 0) {
        logger("AE", LOG_LEVEL_DEBUG, "originator is CSE-ID without security association");
        handle_error(o2pt, RSC_SECURITY_ASSOCIATION_REQUIRED, "originator is CSE-ID without secure context");
        return -1;
    }

    return 0;
}
