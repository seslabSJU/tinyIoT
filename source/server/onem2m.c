#define _XOPEN_SOURCE
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <time.h>
#include <math.h>
#include <ctype.h>
#include <sys/timeb.h>
#include <limits.h>
#include <pthread.h>
#include "onem2m.h"
#include "dbmanager.h"
#include "monitor.h"
#include "httpd.h"
#include "mqttClient.h"
#include "onem2mTypes.h"
#include "config.h"
#include "util.h"
#include "cJSON.h"
#include "coap.h"

#include "jsonparser.h"

// --- TS / TSI resource handlers (implemented in resources/ts.c and resources/tsi.c) ---
int create_ts(oneM2MPrimitive *o2pt, RTNode *parent_rtnode);
int update_ts(oneM2MPrimitive *o2pt, RTNode *target_rtnode);
int create_tsi(oneM2MPrimitive *o2pt, RTNode *parent_rtnode);

static char *get_uri_from_item(cJSON *item, int drt);
static cJSON *build_arp_item(RTNode *node, int rcn, int drt);
static cJSON *get_request_resource_content(oneM2MPrimitive *o2pt, ResourceType ty);

extern ResourceTree *rt;
extern pthread_mutex_t main_lock;

void init_cse(cJSON *cse)
{
	char *ct = get_local_time(0);
	char *csi = (char *)malloc(strlen(CSE_BASE_RI) + 2);
	sprintf(csi, "/%s", CSE_BASE_RI);

	cJSON *srt = cJSON_CreateArray();
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_ACP));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_AE));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CNT));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CIN));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CSE));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_GRP));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_NOD));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CSR));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_SUB));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_TS));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_TSI));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_ACPA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_AEA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CNTA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_GRPA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_TSA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CINA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_CBA));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_FCNT));
	cJSON_AddItemToArray(srt, cJSON_CreateNumber(RT_FCIN));

	cJSON_AddStringToObject(cse, "ct", ct);
	cJSON_AddStringToObject(cse, "ri", CSE_BASE_RI);
	cJSON_AddStringToObject(cse, "lt", ct);
	cJSON_AddStringToObject(cse, "rn", CSE_BASE_NAME);
	cJSON_AddNumberToObject(cse, "cst", SERVER_TYPE);
	cJSON_AddItemToObject(cse, "srt", srt);

	cJSON *acpi = cJSON_CreateArray();
	cJSON_AddItemToArray(acpi, cJSON_CreateString(CSE_BASE_NAME "/defaultACP"));
	cJSON_AddItemToObject(cse, "acpi", acpi);

	cJSON *srv = cJSON_CreateArray();
	cJSON_AddItemToArray(srv, cJSON_CreateString(from_rvi(CSE_RVI)));
	cJSON_AddItemToArray(srv, cJSON_CreateString("4"));

	cJSON_AddItemToObject(cse, "srv", srv);
	cJSON_AddItemToObject(cse, "pi", cJSON_CreateString(""));
	cJSON_AddNumberToObject(cse, "ty", RT_CSE);
	cJSON_AddStringToObject(cse, "uri", CSE_BASE_NAME);
	cJSON_AddStringToObject(cse, "csi", csi);
	cJSON_AddBoolToObject(cse, "rr", true);

	// TODO - add acpi, poa

	free(ct);
	ct = NULL;
	free(csi);
	csi = NULL;
}

void init_acp(cJSON *acp)
{
	char *ct = get_local_time(0);
	char *ptr = NULL;

	cJSON_AddStringToObject(acp, "ct", ct);
	cJSON_AddStringToObject(acp, "lt", ct);

	ptr = resource_identifier(RT_ACP, ct);
	cJSON_AddStringToObject(acp, "ri", ptr);
	cJSON_AddStringToObject(acp, "pi", CSE_BASE_RI);
	cJSON_AddStringToObject(acp, "rn", "defaultACP");
	free(ptr);
	ptr = NULL;
	cJSON *pv = cJSON_CreateObject();
	cJSON *pvs = cJSON_CreateObject();
	cJSON *acr = cJSON_CreateArray();
	cJSON *obj = cJSON_CreateObject();
	cJSON *acor = cJSON_CreateArray();

	cJSON_AddItemToObject(pv, "acr", acr);
	cJSON_AddItemToObject(obj, "acor", acor);

	cJSON_AddItemToArray(acor, cJSON_CreateString("all"));
	cJSON_AddItemToObject(obj, "acop", cJSON_CreateNumber(DEFAULT_ACOP));
	cJSON_AddItemToArray(acr, obj);

	obj = cJSON_CreateObject();
	cJSON_AddItemToObject(obj, "acor", string_to_cjson_string_list_item(ALLOWED_REMOTE_CSE_ID));
	cJSON_AddItemToObject(obj, "acop", cJSON_CreateNumber(ALL_ACOP));
	cJSON_AddItemToArray(acr, obj);

	obj = cJSON_CreateObject();
	acr = cJSON_CreateArray();
	acor = cJSON_CreateArray();

	cJSON_AddItemToObject(pvs, "acr", acr);

	cJSON_AddItemToObject(obj, "acor", acor);
	cJSON_AddItemToArray(acor, cJSON_CreateString(ADMIN_AE_ID));
	cJSON_AddItemToObject(obj, "acop", cJSON_CreateNumber(ALL_ACOP));
	cJSON_AddItemToArray(acr, obj);

	cJSON_AddItemToObject(acp, "pv", pv);
	cJSON_AddItemToObject(acp, "pvs", pvs);

	cJSON_AddNumberToObject(acp, "ty", RT_ACP);
	cJSON_AddStringToObject(acp, "et", get_local_time(DEFAULT_EXPIRE_TIME));

	free(ct);
	ct = NULL;
}

void init_csr(cJSON *csr)
{
	char buf[256] = {0};

	sprintf(buf, "/%s/%s", CSE_BASE_RI, CSE_BASE_NAME);
	cJSON_AddItemToObject(csr, "cb", cJSON_CreateString(buf));
	cJSON *dcse = cJSON_CreateArray();
	cJSON_AddItemToObject(csr, "dcse", dcse);

	cJSON *csz = cJSON_CreateArray();
	cJSON_AddItemToArray(csz, cJSON_CreateString("application/json"));

	cJSON_SetIntValue(cJSON_GetObjectItem(csr, "ty"), RT_CSR);
	cJSON_SetValuestring(cJSON_GetObjectItem(csr, "rn"), CSE_BASE_RI);
	cJSON_DeleteItemFromObject(csr, "ri");
	cJSON_DeleteItemFromObject(csr, "lt");
	cJSON_DeleteItemFromObject(csr, "ct");
	cJSON_DeleteItemFromObject(csr, "et");
	cJSON_DeleteItemFromObject(csr, "srt");
	cJSON_DeleteItemFromObject(csr, "ty");
	cJSON_DeleteItemFromObject(csr, "pi");
	cJSON_DeleteItemFromObject(csr, "at");
	cJSON_DeleteItemFromObject(csr, "aa");
	cJSON_DeleteItemFromObject(csr, "acpi");
}

void add_general_attribute(cJSON *root, RTNode *parent_rtnode, ResourceType ty)
{
	char *ct = get_local_time(0);
	char *ptr = NULL;

	cJSON_AddNumberToObject(root, "ty", ty);
	cJSON_AddStringToObject(root, "ct", ct);

	ptr = resource_identifier(ty, ct);
	cJSON_AddStringToObject(root, "ri", ptr);

	if (cJSON_GetObjectItem(root, "rn") == NULL)
	{
		cJSON_AddStringToObject(root, "rn", ptr);
	}
	free(ptr);
	ptr = NULL;

	cJSON_AddStringToObject(root, "lt", ct);

	cJSON *pi = cJSON_GetObjectItem(parent_rtnode->obj, "ri");
	cJSON_AddStringToObject(root, "pi", pi->valuestring);
	if (!cJSON_GetObjectItem(root, "et"))
	{
		ptr = get_local_time(DEFAULT_EXPIRE_TIME);
		cJSON_AddStringToObject(root, "et", ptr);
		free(ptr);
	}
	ptr = NULL;
	free(ct);
}

RTNode *create_rtnode(cJSON *obj, ResourceType ty)
{
	RTNode *rtnode = (RTNode *)calloc(1, sizeof(RTNode));
	cJSON *uri = NULL;
	cJSON *memberOf = NULL;
	cJSON *pjson = NULL;

	rtnode->ty = ty;
	rtnode->obj = obj;

	rtnode->parent = NULL;
	rtnode->child = NULL;
	rtnode->subs = NULL;
	rtnode->sibling_left = NULL;
	rtnode->sibling_right = NULL;
	rtnode->sub_cnt = 0;
	if ((uri = cJSON_GetObjectItem(obj, "uri")))
	{
		rtnode->uri = strdup(uri->valuestring);
		cJSON_DeleteItemFromObject(obj, "uri");
	}
	rtnode->memberOf = cJSON_DetachItemFromObject(obj, "memberOf");
	if (!rtnode->memberOf)
	{
		rtnode->memberOf = cJSON_CreateArray();
	}
	if ((pjson = cJSON_GetObjectItem(obj, "rr")))
	{
		if (pjson->type != cJSON_True && pjson->type != cJSON_False)
		{
			if (pjson->valueint == 1)
			{
				cJSON_ReplaceItemInObject(obj, "rr", cJSON_CreateTrue());
			}
			else
			{
				cJSON_ReplaceItemInObject(obj, "rr", cJSON_CreateFalse());
			}
		}
	}
	if ((pjson = cJSON_GetObjectItem(obj, "mtv")))
	{
		if (pjson->type != cJSON_True && pjson->type != cJSON_False)
		{
			if (cJSON_IsTrue(pjson) || pjson->valueint == 1)
			{
				cJSON_ReplaceItemInObject(obj, "mtv", cJSON_CreateTrue());
			}
			else
			{
				cJSON_ReplaceItemInObject(obj, "mtv", cJSON_CreateFalse());
			}
		}
	}
	// `mdd` is persisted as an INTEGER column, so a resource restored from the DB
	// carries it as a number. Restore the boolean type here, otherwise
	// cJSON_IsTrue(mdd) is false for every TS loaded at start-up and missing-data
	// detection silently stops working after a restart.
	if ((pjson = cJSON_GetObjectItem(obj, "mdd")))
	{
		if (pjson->type != cJSON_True && pjson->type != cJSON_False)
		{
			if (pjson->valueint == 1)
			{
				cJSON_ReplaceItemInObject(obj, "mdd", cJSON_CreateTrue());
			}
			else
			{
				cJSON_ReplaceItemInObject(obj, "mdd", cJSON_CreateFalse());
			}
		}
	}
	rtnode->rn = strdup(cJSON_GetObjectItem(obj, "rn")->valuestring);

	return rtnode;
}

int update_cb(cJSON *csr, cJSON *cb)
{
	cJSON *dcse = cJSON_GetObjectItem(csr, "dcse");
	cJSON *dcse_item = NULL;
	cJSON *cb_item = NULL;
	int idx = 0;
	cJSON_ArrayForEach(dcse_item, dcse)
	{
		if ((cb_item = cJSON_GetObjectItem(dcse_item, "cb")))
		{
			if (strcmp(cb_item->valuestring, cb->valuestring) == 0)
			{
				cJSON_DeleteItemFromArray(dcse, idx);
				break;
			}
		}
		idx++;
	}
	cJSON_AddItemToArray(dcse, cb);
	return 1;
}

/**
 * @brief update cnt on cin change
 * @param cnt_rtnode rtnode of cnt
 * @param cin_rtnode rtnode of cin
 * @param sign 1 for create, -1 for delete
 * @return 0 for success, -1 for fail
 */
int update_cnt_cin(RTNode *cnt_rtnode, RTNode *cin_rtnode, int sign)
{
	if (!cnt_rtnode || !cin_rtnode)
		return -1;
	cJSON *cnt = cnt_rtnode->obj;
	cJSON *cin = cin_rtnode->obj;
	if (!cnt || !cin)
		return -1;
	cJSON *cni = cJSON_GetObjectItem(cnt, "cni");
	cJSON *cbs = cJSON_GetObjectItem(cnt, "cbs");
	cJSON *st = cJSON_GetObjectItem(cnt, "st");
	cJSON *mia = cJSON_GetObjectItem(cnt, "mia");

	if (mia && mia->valueint > 0 && sign == 1) {
        time_t now = time(NULL);
        RTNode *expired[128];
		memset(expired, 0, sizeof(expired));
        int exp_cnt = 0;
        RTNode *child = cnt_rtnode->child;
        while (child) {
             if (child->ty == RT_CIN) {
                cJSON *ct = cJSON_GetObjectItem(child->obj, "ct");
                struct tm tmv = {0};
                strptime(ct->valuestring, "%Y%m%dT%H%M%S", &tmv);
                // ct is UTC (see get_local_time), so it must be converted back
                // with timegm(); mktime() re-applied the local UTC offset and
                // made every <cin> look older or younger than it is by that much.
                time_t created = timegm(&tmv);
                if (difftime(now, created) > mia->valueint) {
					if (exp_cnt < 128){
						expired[exp_cnt++] = child;
					}
					else {
						logger("O2M", LOG_LEVEL_INFO, "Too Many Expired CIN");
					}
                    
                }
            }
            child = child->sibling_right;
        }

        for (int i = 0; i < exp_cnt; i++) {
            RTNode *n = expired[i];
            update_cnt_cin(cnt_rtnode, n, -1);
            db_delete_onem2m_resource(n);
            free_rtnode(n);
        }
    }

	cJSON_SetIntValue(cni, cni->valueint + sign);
	cJSON_SetIntValue(cbs, cbs->valueint + (sign * cJSON_GetObjectItem(cin, "cs")->valueint));
	cJSON_SetIntValue(st, st->valueint + 1);
	logger("O2", LOG_LEVEL_DEBUG, "cni: %d, cbs: %d, st: %d", cni->valueint, cbs->valueint, st->valueint);

	if (sign == 1)
		delete_cin_under_cnt_mni_mbs(cnt_rtnode);

	db_update_resource(cnt, get_ri_rtnode(cnt_rtnode), RT_CNT);

	return 0;
}

int update_fcnt_fcin(RTNode *fcnt_rtnode, RTNode *fcin_rtnode, int sign)
{
	if (!fcnt_rtnode || !fcin_rtnode)
		return -1;
	cJSON *fcnt = fcnt_rtnode->obj;
	cJSON *fcin = fcin_rtnode->obj;
	if (!fcnt || !fcin)
		return -1;
	cJSON *cni = cJSON_GetObjectItem(fcnt, "cni");
	cJSON *cbs = cJSON_GetObjectItem(fcnt, "cbs");
	cJSON *fcin_cs = cJSON_GetObjectItem(fcin, "cs");

	if (!cni || !cbs || !fcin_cs)
		return -1;

	cJSON_SetIntValue(cni, cni->valueint + sign);
	cJSON_SetIntValue(cbs, cbs->valueint + (sign * fcin_cs->valueint));
	logger("O2", LOG_LEVEL_DEBUG, "FCIN cni: %d, cbs: %d", cni->valueint, cbs->valueint);

	db_update_resource(fcnt, get_ri_rtnode(fcnt_rtnode), RT_FCNT);

	return 0;
}

int delete_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	logger("O2M", LOG_LEVEL_INFO, "Delete oneM2M resource");
	if (target_rtnode->ty == RT_CSE)
	{
		handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "CSE can not be deleted");
		return RSC_OPERATION_NOT_ALLOWED;
	}
	if (check_privilege(o2pt, target_rtnode, ACOP_DELETE) == -1)
	{
		return o2pt->rsc;
	}
	cJSON *root = NULL, *lim = NULL, *ofst = NULL, *lvl = NULL;
	lim = cJSON_GetObjectItem(o2pt->fc, "lim");
	ofst = cJSON_GetObjectItem(o2pt->fc, "ofst");
	lvl = cJSON_GetObjectItem(o2pt->fc, "lvl");

	make_response_body(o2pt, target_rtnode);

#if MONO_THREAD == 0
	pthread_mutex_lock(&main_lock);
#endif
	delete_process(o2pt, target_rtnode);
	db_delete_onem2m_resource(target_rtnode);

	if (target_rtnode->ty == RT_CIN)
	{

		// logger("O2M", LOG_LEVEL_DEBUG, "delete cin rtnode %s", target_rtnode->rn);
		if (!strcmp(target_rtnode->rn, "la"))
		{
			cJSON_Delete(target_rtnode->obj);
			target_rtnode->obj = db_get_cin_laol(target_rtnode->parent, 0);
			if (!target_rtnode->obj)
			{
				free_rtnode(target_rtnode);
			}
		}
		else
		{
			free_rtnode(target_rtnode);
		}
	}
	else if (target_rtnode->ty == RT_FCIN && o2pt->rvi >= RVI_4)
	{
		cJSON *ri_obj = cJSON_GetObjectItem(target_rtnode->obj, "ri");
		if (ri_obj && target_rtnode->parent)
		{
			RTNode *child = target_rtnode->parent->child;
			while (child)
			{
				RTNode *next = child->sibling_right;
				if (child != target_rtnode && child->ty == RT_FCIN)
				{
					cJSON *cri = cJSON_GetObjectItem(child->obj, "ri");
					if (cri && strcmp(cri->valuestring, ri_obj->valuestring) == 0)
					{
						free_rtnode(child);
						break;
					}
				}
				child = next;
			}
		}
		free_rtnode(target_rtnode);
	}
	else
	{
		free_rtnode(target_rtnode);
	}
#if MONO_THREAD == 0
	pthread_mutex_unlock(&main_lock);
#endif

	target_rtnode = NULL;
	o2pt->rsc = RSC_DELETED;
	return RSC_DELETED;
}

static void notify_delete_of_resource(RTNode *rtnode);

int delete_process(oneM2MPrimitive *o2pt, RTNode *rtnode)
{
	cJSON *csr, *dcse, *dcse_item;
	cJSON *pjson = NULL;
	cJSON *update_obj = NULL;
	RTNode *ptr_rtnode = NULL;
	int idx = 0;
	notify_delete_of_resource(rtnode);
	if (rtnode->child)
	{
		ptr_rtnode = rtnode->child;
		while (ptr_rtnode)
		{
			delete_process(o2pt, ptr_rtnode);
			ptr_rtnode = ptr_rtnode->sibling_right;
		}
	}
	logger("O2M", LOG_LEVEL_DEBUG, "delete_process [%s]", rtnode->uri);
	switch (rtnode->ty)
	{
	case RT_ACP:
		break;
	case RT_AE:
		pjson = cJSON_GetObjectItem(rtnode->obj, "nl");
		if (cJSON_IsString(pjson))
		{
			unlink_ae_from_nod(pjson->valuestring, get_ri_rtnode(rtnode));
		}
		pjson = NULL;
		break;
	case RT_NOD:
		unlink_nod_from_aes(rtnode);
		break;
	case RT_CNT:
		break;
	case RT_CIN:
		update_cnt_cin(rtnode->parent, rtnode, -1);
		break;
	case RT_FCNT:
		break;
	case RT_FCIN:
		update_fcnt_fcin(rtnode->parent, rtnode, -1);
		break;
	case RT_SUB:
		// Report whatever missing data points this subscription was still
		// counting towards its md.num threshold before it goes away.
		ts_md_flush_sub(rtnode);
		detach_subs(rtnode->parent, rtnode);
		break;
	case RT_CSR:
		logger("O2M", LOG_LEVEL_DEBUG, "delete csr");
		csr = rtnode->obj;
		dcse = cJSON_GetObjectItem(rt->cb->obj, "dcse");
		dcse_item = NULL;
		idx = cJSON_getArrayIdx(dcse, cJSON_GetObjectItem(csr, "csi")->valuestring);
		if (idx != -1)
			cJSON_DeleteItemFromArray(dcse, idx);
		update_remote_csr_dcse();
		detach_csrlist(rtnode);
		break;
	case RT_GRP:
		cJSON_ArrayForEach(pjson, cJSON_GetObjectItem(rtnode->obj, "mid"))
		{
			ptr_rtnode = find_rtnode(pjson->valuestring);
			if (ptr_rtnode)
			{
				logger("O2M", LOG_LEVEL_DEBUG, "delete %s from memberOf[%s] ", rtnode->uri, ptr_rtnode->uri);
				idx = cJSON_getArrayIdx(ptr_rtnode->memberOf, rtnode->uri);
				logger("O2M", LOG_LEVEL_DEBUG, "%d", idx);
				if (idx >= 0)
					cJSON_DeleteItemFromArray(ptr_rtnode->memberOf, idx);

				update_obj = cJSON_CreateObject();
				cJSON_AddItemToObject(update_obj, "memberOf", ptr_rtnode->memberOf);
				db_update_resource(update_obj, cJSON_GetObjectItem(ptr_rtnode->obj, "ri")->valuestring, ptr_rtnode->ty);
				cJSON_DetachItemFromObject(update_obj, "memberOf");
				cJSON_Delete(update_obj);
			}
		}
		break;
	case RT_TS:
		// Drop the missing-data detection state. Without this the monitoring
		// thread keeps an armed deadline and a running total for a resource
		// that no longer exists, and both lists grow for the life of the process.
		ts_md_disarm(get_ri_rtnode(rtnode));
		break;
	case RT_TSI:
		// When deleting a TSI, update the parent TS aggregate counters (cni/cbs) and lt.
		if (rtnode->parent && rtnode->parent->ty == RT_TS && rtnode->parent->obj && rtnode->obj) {
			cJSON *ts = rtnode->parent->obj;
			cJSON *tsi = rtnode->obj;

			cJSON *cni = cJSON_GetObjectItem(ts, "cni");
			cJSON *cbs = cJSON_GetObjectItem(ts, "cbs");
			cJSON *csObj = cJSON_GetObjectItem(tsi, "cs");
			int cs = (csObj && cJSON_IsNumber(csObj)) ? (int)cJSON_GetNumberValue(csObj) : 0;

			int new_cni = (cni && cJSON_IsNumber(cni)) ? ((int)cJSON_GetNumberValue(cni) - 1) : 0;
			if (new_cni < 0) new_cni = 0;
			int new_cbs = (cbs && cJSON_IsNumber(cbs)) ? ((int)cJSON_GetNumberValue(cbs) - cs) : 0;
			if (new_cbs < 0) new_cbs = 0;

			if (cni && cJSON_IsNumber(cni)) {
				cJSON_SetNumberValue(cni, new_cni);
			} else {
				cJSON_DeleteItemFromObject(ts, "cni");
				cJSON_AddNumberToObject(ts, "cni", new_cni);
			}

			if (cbs && cJSON_IsNumber(cbs)) {
				cJSON_SetNumberValue(cbs, new_cbs);
			} else {
				cJSON_DeleteItemFromObject(ts, "cbs");
				cJSON_AddNumberToObject(ts, "cbs", new_cbs);
			}

			// Update lt (and persist it) so monitor logic stays consistent.
			char *now_lt = get_local_time(0);
			if (now_lt) {
				if (cJSON_GetObjectItem(ts, "lt")) {
					cJSON_ReplaceItemInObject(ts, "lt", cJSON_CreateString(now_lt));
				} else {
					cJSON_AddStringToObject(ts, "lt", now_lt);
				}
				db_general_set_lt(get_ri_rtnode(rtnode->parent), now_lt);
				free(now_lt);
			}

			// Persist TS aggregate update.
			db_update_resource(ts, get_ri_rtnode(rtnode->parent), RT_TS);
		}
		break;
	case RT_AEA:
		break;
	case RT_CBA:
		break;
	}
	cJSON *member;
	RTNode *grp_rtnode = NULL;

	cJSON_ArrayForEach(member, rtnode->memberOf)
	{
		grp_rtnode = find_rtnode(member->valuestring);
		if (!grp_rtnode)
		{
			logger("O2M", LOG_LEVEL_ERROR, "Node of MemberOf missing - INTERNAL SERVER ERROR");
			continue;
		}
		logger("O2M", LOG_LEVEL_DEBUG, "delete[%s] memberOf %s", grp_rtnode->uri, member->valuestring);
		pjson = cJSON_GetObjectItem(grp_rtnode->obj, "mid");
		idx = cJSON_getArrayIdx(pjson, cJSON_GetObjectItem(rtnode->obj, "ri")->valuestring);
		if (idx >= 0)
		{
			cJSON_DeleteItemFromArray(pjson, idx);
			cJSON_SetIntValue(cJSON_GetObjectItem(grp_rtnode->obj, "cnm"), cJSON_GetArraySize(pjson));
		}

		db_update_resource(grp_rtnode->obj, cJSON_GetObjectItem(grp_rtnode->obj, "ri")->valuestring, grp_rtnode->ty);
	}

	Operation op = o2pt->op;
	o2pt->op = OP_DELETE;
	notify_via_sub(o2pt, rtnode);
	o2pt->op = op;

	cJSON *at_list = cJSON_GetObjectItem(rtnode->obj, "at");
	cJSON *at = NULL;

	cJSON_ArrayForEach(at, at_list)
	{
		oneM2MPrimitive *deannc_o2pt = (oneM2MPrimitive *)calloc(1, sizeof(oneM2MPrimitive));
		deannc_o2pt->op = OP_DELETE;
		deannc_o2pt->to = strdup(at->valuestring);
		deannc_o2pt->fr = strdup("/" CSE_BASE_RI);
		deannc_o2pt->ty = rtnode->ty + 10000;
		deannc_o2pt->rqi = strdup("deannounce");
		deannc_o2pt->rvi = CSE_RVI;
		deannc_o2pt->isForwarding = true;

		send_onem2m_request(deannc_o2pt, at->valuestring);
		free_o2pt(deannc_o2pt);
	}

	if ((rtnode->ty == RT_CNT || rtnode->ty == RT_FCNT) && rtnode->parent && rtnode->parent->ty == RT_FCNT)
	{
		increment_parent_statetag(rtnode->parent);
	}

	return 1;
}
/**
 * @brief find the index of value in String Array
 * @param arr String Array
 * @param value value to find
 * @return index of value in String Array, -1 if not found
 */
int cJSON_getArrayIdx(cJSON *arr, char *value)
{
	if (!arr)
		return -1;
	cJSON *item = NULL;
	int idx = 0;
	cJSON_ArrayForEach(item, arr)
	{
		if (strcmp(item->valuestring, value) == 0)
		{
			return idx;
		}
		idx++;
	}
	return -1;
}

void free_rtnode(RTNode *rtnode)
{
	if (rtnode->uri)
	{
		free(rtnode->uri);
		rtnode->uri = NULL;
	}
	if (rtnode->rn)
	{
		free(rtnode->rn);
		rtnode->rn = NULL;
	}
	if (rtnode->obj)
	{
		cJSON_Delete(rtnode->obj);
		rtnode->obj = NULL;
	}
	if (rtnode->parent && rtnode->parent->child == rtnode)
	{
		rtnode->parent->child = rtnode->sibling_right;
	}
	if (rtnode->sibling_left)
	{
		rtnode->sibling_left->sibling_right = rtnode->sibling_right;
	}
	if (rtnode->sibling_right)
	{
		rtnode->sibling_right->sibling_left = rtnode->sibling_left;
	}
	if (rtnode->child)
	{
		while (rtnode->child)
		{
			free_rtnode(rtnode->child);
		}
	}

	if (rtnode->subs)
	{
		free_all_nodelist(rtnode->subs);

		rtnode->subs = NULL;
	}

	if (rtnode->memberOf)
	{
		cJSON_Delete(rtnode->memberOf);
		rtnode->memberOf = NULL;
	}

	free(rtnode);
}

void free_rtnode_list(RTNode *rtnode)
{
	RTNode *right = NULL;
	while (rtnode)
	{
		right = rtnode->sibling_right;
		free_rtnode(rtnode);
		rtnode = right;
	}
}

static bool has_candidate_discovery_privilege(oneM2MPrimitive *o2pt, cJSON *candidate)
{
	cJSON *val = cJSON_GetObjectItem(candidate, "val");
	if (!val || !cJSON_IsString(val))
	{
		return false;
	}

	RTNode *candidate_rtnode = find_rtnode(val->valuestring);
	if (!candidate_rtnode)
	{
		candidate_rtnode = find_rtnode_by_ri(val->valuestring);
	}
	if (!candidate_rtnode)
	{
		logger("MAIN", LOG_LEVEL_DEBUG, "Discovery candidate not found: %s", val->valuestring);
		return false;
	}

	oneM2MPrimitive *probe = NULL;
	o2ptcpy(&probe, o2pt);
	if (!probe)
	{
		return false;
	}

	int allowed = check_privilege(probe, candidate_rtnode, ACOP_DISCOVERY);
	free_o2pt(probe);
	return allowed == 0;
}

static cJSON *filter_discovery_candidates(oneM2MPrimitive *o2pt, cJSON *candidates)
{
	cJSON *filtered = cJSON_CreateArray();
	cJSON *candidate = NULL;

	cJSON_ArrayForEach(candidate, candidates)
	{
		if (has_candidate_discovery_privilege(o2pt, candidate))
		{
			cJSON_AddItemToArray(filtered, cJSON_Duplicate(candidate, true));
		}
	}

	cJSON_Delete(candidates);
	return filtered;
}

int create_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *parent_rtnode)
{
	int rsc = 0;
	char err_msg[256] = {0};
	int e = check_resource_type_invalid(o2pt);
	if (e != -1)
		e = check_payload_empty(o2pt);
	if (e != -1)
		e = check_resource_type_equal(o2pt);
	if (e != -1)
		e = check_privilege(o2pt, parent_rtnode, ACOP_CREATE);
	if (e != -1)
		e = check_rn_duplicate(o2pt, parent_rtnode);
	if (e == -1)
		return o2pt->rsc;

	// <flexContainer> and its announced variant carry specialization-specific
	// attributes, which are not in the ATTRIBUTES template
	if (o2pt->ty != RT_FCNT && o2pt->ty != RT_FCIN && o2pt->ty != RT_FCNTA)
	{
		if (!is_attr_valid(o2pt->request_pc, o2pt->ty, err_msg))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, err_msg);
		}
	}

	if (!isValidChildType(parent_rtnode->ty, o2pt->ty))
	{
		if (o2pt->ty == RT_SUB)
		{
			return handle_error(o2pt, RSC_TARGET_NOT_SUBSCRIBABLE, "target not subscribable");
		}
		// FCIN cannot be created via API - special case
		if (o2pt->ty == RT_FCIN)
		{
			return handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "creating FCIN is forbidden");
		}
		return handle_error(o2pt, RSC_INVALID_CHILD_RESOURCETYPE, "child type error");
	}

	cJSON *pjson = cJSON_GetObjectItem(o2pt->request_pc, get_resource_key(o2pt->ty));
	if (!pjson && o2pt->ty == RT_FCNTA)
		pjson = getResource(o2pt->request_pc, o2pt->ty);
	if (!pjson && o2pt->ty == RT_FCNT)
	{
		cJSON *item = o2pt->request_pc->child;
		while (item)
		{
			if (item->type == cJSON_Object && item->string)
			{
				cJSON *cnd = cJSON_GetObjectItem(item, "cnd");
				if (cnd && cnd->type == cJSON_String && strchr(item->string, ':'))
				{
					pjson = item;
					break;
				}
			}
			item = item->next;
		}
	}

	if (pjson)
	{
		cJSON *et_obj = cJSON_GetObjectItem(pjson, "et");

		// CB & CBA don't have "et" attribute
		if (o2pt->ty == RT_CBA) {
			if (et_obj) cJSON_DeleteItemFromObject(pjson, "et");
		}
		else if (et_obj && !isETvalid(et_obj->valuestring))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `et` is invalid");
		}
	}

	switch (o2pt->ty)
	{
	case RT_AE:
		logger("O2M", LOG_LEVEL_INFO, "Create AE");
		rsc = create_ae(o2pt, parent_rtnode);
		break;

	case RT_CNT:
		logger("O2M", LOG_LEVEL_INFO, "Create CNT");
		rsc = create_cnt(o2pt, parent_rtnode);
		break;

	case RT_CIN:
		logger("O2M", LOG_LEVEL_INFO, "Create CIN");
		rsc = create_cin(o2pt, parent_rtnode);

		break;

	case RT_SUB:
		logger("O2M", LOG_LEVEL_INFO, "Create SUB");
		rsc = create_sub(o2pt, parent_rtnode);
		break;

	case RT_ACP:
		logger("O2M", LOG_LEVEL_INFO, "Create ACP");
		rsc = create_acp(o2pt, parent_rtnode);
		break;

	case RT_GRP:
		logger("O2M", LOG_LEVEL_INFO, "Create GRP");
		rsc = create_grp(o2pt, parent_rtnode);
		break;

	case RT_CSR:
		logger("O2M", LOG_LEVEL_INFO, "Create CSR");
		rsc = create_csr(o2pt, parent_rtnode);
		break;

	case RT_NOD:
		logger("O2M", LOG_LEVEL_INFO, "Create NOD");
		rsc = create_nod(o2pt, parent_rtnode);
		break;
	
	case RT_TS:
		logger("O2M", LOG_LEVEL_INFO, "Create TS");
		rsc = create_ts(o2pt, parent_rtnode);
		break;

	case RT_TSI:
		logger("O2M", LOG_LEVEL_INFO, "Create TSI");
		rsc = create_tsi(o2pt, parent_rtnode);
		break;

	case RT_FCNT:
		logger("O2M", LOG_LEVEL_INFO, "Create FCNT");
		rsc = create_fcnt(o2pt, parent_rtnode);
		break;

	case RT_FCIN:
		// FCIN can only be created internally by FCNT (RVI >= 4)
		if (o2pt->rvi >= RVI_4)
		{
			logger("O2M", LOG_LEVEL_INFO, "Create FCIN - forbidden");
			rsc = create_fcin(o2pt, parent_rtnode);
		}
		else
		{
			logger("O2M", LOG_LEVEL_INFO, "FCIN not supported for RVI < 4");
			rsc = handle_error(o2pt, RSC_BAD_REQUEST, "resource type not supported");
		}
		break;

	case RT_ACPA:
	case RT_AEA:
	case RT_CBA:
	case RT_CSRA:
	case RT_CNTA:
	case RT_CINA:
	case RT_GRPA:
	case RT_TSA:
	case RT_FCNTA:
		logger("O2M", LOG_LEVEL_INFO, "Create ANNC");
		rsc = create_annc(o2pt, parent_rtnode);
		break;

	case RT_MIXED:
		handle_error(o2pt, RSC_BAD_REQUEST, "resource type error");
		rsc = o2pt->rsc;
	}

	if (rsc == RSC_CREATED && (o2pt->ty == RT_CNT || o2pt->ty == RT_FCNT) && parent_rtnode && parent_rtnode->ty == RT_FCNT)
	{
		increment_parent_statetag(parent_rtnode);
	}

	return rsc;
}

int retrieve_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	logger("TEST", LOG_LEVEL_DEBUG, "Retrieve oneM2M resource [%s]", target_rtnode->uri);
	int rsc = 0;
	int rcn = o2pt->rcn;
	cJSON *descendant_arr = NULL;
	cJSON *target_obj = NULL;
	int e = check_privilege(o2pt, target_rtnode, ACOP_RETRIEVE);
	if (e == -1)
		return o2pt->rsc;

	// 타겟 리소스 fc 매칭 확인.
	// if (rcn != RCN_CHILD_RESOURCE_REFERENCES && rcn != RCN_CHILD_RESOURCES) {
	// 	if (o2pt->fc && !isResourceAptFC(o2pt, target_rtnode, o2pt->fc))
	// 	{
	// 		return handle_error(o2pt, RSC_NOT_FOUND, "resource not found");
	// 	}
	// }
	// fc가 없거나 있는데 통과한 경우.

	// target 리소스가 필요 없는 경우를 제하고 빌드.
	if (!(rcn == RCN_CHILD_RESOURCES) && !(rcn == RCN_CHILD_RESOURCE_REFERENCES)) {
		target_obj = build_target_resource(o2pt, target_rtnode);
	}

	char *arp_str = NULL;
	if (o2pt->fc) {
		cJSON *arp = cJSON_GetObjectItem(o2pt->fc, "arp");
		if (arp) arp_str = strdup(arp->valuestring);
	}
	// 자손 리소스가 필요한 경우 어떤 방식으로 탐색할지 결정.
	// 현재 target이 리프노드라거나 하는 경우 반영 안됨.
	if (rcn == RCN_ATTRIBUTES_AND_CHILD_RESOURCES || rcn == RCN_CHILD_RESOURCES)
	{
		descendant_arr = db_get_descendants(o2pt, target_rtnode, false);
	} else if (rcn == RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES || rcn == RCN_CHILD_RESOURCE_REFERENCES) {
		descendant_arr = db_get_descendants(o2pt, target_rtnode, true);
	}

	if (arp_str) {
		cJSON *filtered_arr = cJSON_CreateArray();
		cJSON *item = NULL;
		cJSON_ArrayForEach(item, descendant_arr) {
			char *uri = get_uri_from_item(item, o2pt->drt);
			if (!uri) continue;

			char arp_uri[1024];
			snprintf(arp_uri, sizeof(arp_uri), "%s/%s", uri, arp_str);
			logger("O2M", LOG_LEVEL_DEBUG, "Filtering descendant with ARP URI: %s", arp_uri);
			RTNode *found_rtnode = find_rtnode(arp_uri);
			if (!found_rtnode) {
				continue;
			}

			cJSON *result_item = build_arp_item(found_rtnode, o2pt->rcn, o2pt->drt);
			if (result_item) cJSON_AddItemToArray(filtered_arr, result_item);
		}
		cJSON_Delete(descendant_arr);
		descendant_arr = filtered_arr;
		free(arp_str);
	}

	make_response_body_retrieve(o2pt, target_rtnode, target_obj, descendant_arr);

	o2pt->rsc = RSC_OK;
	return RSC_OK;
}

// int retrieve_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
// {
// 	int rsc = 0;
// 	int e = check_privilege(o2pt, target_rtnode, ACOP_RETRIEVE);
// 	if (e == -1)
// 		return o2pt->rsc;

// 	make_response_body(o2pt, target_rtnode);

// 	o2pt->rsc = RSC_OK;
// 	return RSC_OK;
// }

static cJSON *get_request_resource_content(oneM2MPrimitive *o2pt, ResourceType ty)
{
	if (!o2pt || !o2pt->request_pc)
	{
		return NULL;
	}

	char *resource_key = get_resource_key(ty);
	cJSON *resource = resource_key ? cJSON_GetObjectItem(o2pt->request_pc, resource_key) : NULL;
	if (!resource && ty == RT_FCNT)
	{
		cJSON *item = o2pt->request_pc->child;
		while (item)
		{
			if (item->type == cJSON_Object && item->string && strchr(item->string, ':'))
			{
				resource = item;
				break;
			}
			item = item->next;
		}
	}

	return resource;
}

int update_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	if(target_rtnode->ty == RT_CSE) {
		logger("O2M", LOG_LEVEL_INFO, "CSE cannot be updated");
	    return handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "CSE cannot be updated");
    }

	if(target_rtnode->ty == RT_FCIN) {
		logger("O2M", LOG_LEVEL_INFO, "FCIN cannot be updated");
	    return handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "updating FCIN is forbidden");
    }

	int rsc = 0;
	char err_msg[256] = {0};
	o2pt->ty = target_rtnode->ty;

	// CIN and TSI are immutable — reject UPDATE before privilege check
	if (target_rtnode->ty == RT_CIN)
		return handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` for cin is not allowed");
	if (target_rtnode->ty == RT_TSI)
		return handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` for tsi is not allowed");

	int e = check_payload_empty(o2pt);
	ResourceType ty = parse_object_type_cjson(o2pt->request_pc);
	if (e != -1)
		e = check_resource_type_equal(o2pt);

	cJSON *resource_content = get_request_resource_content(o2pt, ty);
	cJSON *new_acpi = resource_content ? cJSON_GetObjectItem(resource_content, "acpi") : NULL;
	if (e != -1 && new_acpi && cJSON_GetArraySize(resource_content) != 1)
	{
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` shall be the only attribute in an UPDATE request");
	}

	if (e != -1)
	{
		if (new_acpi)
			e = check_acpi_update_privilege(o2pt, target_rtnode);
		else
			e = check_privilege(o2pt, target_rtnode, ACOP_UPDATE);
	}
	// if (e != -1)
	// 	e = check_rn_duplicate(o2pt, target_rtnode->parent);
	if (e == -1)
		return o2pt->rsc;

	// <flexContainer> and its announced variant carry specialization-specific
	// attributes, which are not in the ATTRIBUTES template
	if (o2pt->ty != RT_FCNT && o2pt->ty != RT_FCIN && o2pt->ty != RT_FCNTA)
	{
		if (!is_attr_valid(o2pt->request_pc, o2pt->ty, err_msg))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, err_msg);
		}
	}

	cJSON *pjson = resource_content ? cJSON_GetObjectItem(resource_content, "et") : NULL;
	if (pjson && !isETvalid(pjson->valuestring))
	{
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `et` is invalid");
	}

	cJSON *prev_aa = cJSON_Duplicate(cJSON_GetObjectItem(target_rtnode->obj, "aa"), 1);
	cJSON *upd_body_snap = cJSON_Duplicate(getResource(o2pt->request_pc, target_rtnode->ty), 1);
	// rcn=modifiedAttributes needs the resource and the request as they were before the handler ran
	cJSON *rcn9_before = NULL, *rcn9_req = NULL;
	if (o2pt->rcn == RCN_MODIFIED_ATTRIBUTES && o2pt->request_pc && o2pt->request_pc->child)
	{
		rcn9_before = cJSON_Duplicate(target_rtnode->obj, 1);
		rcn9_req = cJSON_Duplicate(o2pt->request_pc->child, 1);
	}

	switch (ty)
	{
	case RT_AE:
		logger("O2M", LOG_LEVEL_INFO, "Update AE");
		rsc = update_ae(o2pt, target_rtnode);
		break;

	case RT_CNT:
		logger("O2M", LOG_LEVEL_INFO, "Update CNT");
		rsc = update_cnt(o2pt, target_rtnode);
		break;

	case RT_CIN:
		logger("O2M", LOG_LEVEL_INFO, "Update CIN");
		rsc = handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` for cin is not allowed");
		break;

	case RT_SUB:
		logger("O2M", LOG_LEVEL_INFO, "Update SUB");
		rsc = update_sub(o2pt, target_rtnode);
		break;

	case RT_ACP:
		logger("O2M", LOG_LEVEL_INFO, "Update ACP");
		rsc = update_acp(o2pt, target_rtnode);
		break;

	case RT_GRP:
		logger("O2M", LOG_LEVEL_INFO, "Update GRP");
		rsc = update_grp(o2pt, target_rtnode);
		break;

	case RT_CSR:
		logger("O2M", LOG_LEVEL_INFO, "Update CSR");
		rsc = update_csr(o2pt, target_rtnode);
		break;

	case RT_NOD:
		logger("O2M", LOG_LEVEL_INFO, "Update NOD");
		rsc = update_nod(o2pt, target_rtnode);
		break;

	case RT_FCNT:
		logger("O2M", LOG_LEVEL_INFO, "Update FCNT");
		rsc = update_fcnt(o2pt, target_rtnode);
		break;

	case RT_FCIN:
		// FCIN cannot be updated directly (RVI >= 4)
		if (o2pt->rvi >= RVI_4)
		{
			logger("O2M", LOG_LEVEL_INFO, "Update FCIN - forbidden");
			rsc = update_fcin(o2pt, target_rtnode);
		}
		else
		{
			logger("O2M", LOG_LEVEL_INFO, "FCIN not supported for RVI < 4");
			rsc = handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` is unsupported");
		}
	case RT_TS:
		logger("O2M", LOG_LEVEL_INFO, "Update TS");
		rsc = update_ts(o2pt, target_rtnode);
		break;

	case RT_TSI:
		logger("O2M", LOG_LEVEL_INFO, "Update TSI");
		rsc = handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` for tsi is not allowed");
		break;

	// sync from the original's Hosting CSE on every release; update_annc() limits
	// bi-directional updates (from anyone else) to R4
	case RT_ACPA:
	case RT_CBA:
	case RT_CSRA:
	case RT_AEA:
	case RT_CNTA:
	case RT_CINA:
	case RT_GRPA:
	case RT_TSA:
	case RT_FCNTA:
		rsc = update_annc(o2pt, target_rtnode);
		break;

	default:
		handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "operation `update` is unsupported");
		rsc = o2pt->rsc;
	}
	if (rsc < RSC_BAD_REQUEST)
		announce_to_annc(o2pt, target_rtnode, prev_aa, upd_body_snap);
	if (rsc < RSC_BAD_REQUEST && rcn9_before)
	{
		cJSON *root = cJSON_CreateObject();
		cJSON_AddItemToObject(root, rcn9_req->string, modified_attributes(rcn9_before, target_rtnode->obj, rcn9_req));
		cJSON_Delete(o2pt->response_pc);
		o2pt->response_pc = root;
	}
	cJSON_Delete(rcn9_before);
	cJSON_Delete(rcn9_req);
	cJSON_Delete(prev_aa);
	cJSON_Delete(upd_body_snap);
	return rsc;
}

int fopt_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *parent_rtnode)
{
	int rsc = 0;
	int cnm = 0;
	int idx = 1;
	bool updated = false;

	RTNode *target_rtnode = NULL;
	oneM2MPrimitive *req_o2pt = NULL;
	cJSON *new_pc = NULL;
	cJSON *agr = NULL;
	cJSON *rsp = NULL;
	cJSON *json = NULL;
	cJSON *grp = NULL;

	int mt = 0;

	if (parent_rtnode == NULL)
	{
		o2pt->rsc = RSC_NOT_FOUND;
		return RSC_NOT_FOUND;
	}
	logger("O2M", LOG_LEVEL_DEBUG, "handle fopt");

	mt = cJSON_GetObjectItem(parent_rtnode->obj, "mt")->valueint;

	if (check_macp_privilege(o2pt, parent_rtnode, op_to_acop(o2pt->op)) == -1)
	{
		return o2pt->rsc;
	}

	grp = parent_rtnode->obj;
	if (!grp)
	{
		o2pt->rsc = RSC_INTERNAL_SERVER_ERROR;
		return RSC_INTERNAL_SERVER_ERROR;
	}

	if ((cnm = cJSON_GetObjectItem(grp, "cnm")->valueint) == 0)
	{
		logger("O2M", LOG_LEVEL_DEBUG, "No member to fanout");
		return o2pt->rsc = RSC_NO_MEMBERS;
	}

	//o2ptcpy(&req_o2pt, o2pt);

	new_pc = cJSON_CreateObject();
	cJSON_AddItemToObject(new_pc, "m2m:agr", agr = cJSON_CreateObject());
	cJSON_AddItemToObject(agr, "m2m:rsp", rsp = cJSON_CreateArray());
	cJSON *mid_arr = cJSON_Duplicate(cJSON_GetObjectItem(grp, "mid"), true);
	cJSON *mid_obj = NULL;
	cJSON_ArrayForEach(mid_obj, mid_arr)
	{
        rsc = 0;
        char *mid = cJSON_GetStringValue(mid_obj);
        if (mid == NULL || strlen(mid) == 0)
            continue;
		logger("O2M", LOG_LEVEL_DEBUG, "Processing member: %s", mid);

		oneM2MPrimitive *memberReq = NULL;
		o2ptcpy(&memberReq, o2pt);

		
		if (memberReq->to)
			free(memberReq->to);
        if (o2pt->fopt)
        {
            if (strncmp(mid, CSE_BASE_NAME, strlen(CSE_BASE_NAME)) != 0)
            {
				char *temp = ri_to_uri(mid);
            	memberReq->to = malloc(strlen(temp) + strlen(o2pt->fopt) + 2);
            	sprintf(memberReq->to, "%s%s", temp, o2pt->fopt);
            	//free(temp);
			}
			else
        	{
				memberReq->to = malloc(strlen(mid) + strlen(o2pt->fopt) + 2);
				sprintf(memberReq->to, "%s%s", mid, o2pt->fopt);
        	}
			logger("O2M", LOG_LEVEL_DEBUG, "Request to: %s", memberReq->to);
        }
        else
        {
			memberReq->to = malloc(strlen(mid) + 2);
			sprintf(memberReq->to, "%s", mid);
        }
		memberReq->isFopt = false;


        ResourceAddressingType RAT = checkResourceAddressingType(mid);
        if (RAT == CSE_RELATIVE)
        {
			target_rtnode = find_rtnode(memberReq->to);
        }
        else if (RAT == SP_RELATIVE)
        {
			if (isSpRelativeLocal(memberReq->to))
            {
				target_rtnode = find_rtnode(memberReq->to);
            }
            else
            {
				target_rtnode = get_remote_resource(memberReq->to, memberReq->fr, &rsc);
                if (!target_rtnode)
                {
					memberReq->rsc = rsc;
					logger("O2M", LOG_LEVEL_DEBUG, "Response code: %d", rsc);
                }
            }
        }
        if (target_rtnode)
        {
			if (o2pt->op == OP_CREATE && mt == RT_MIXED && !isValidChildType(target_rtnode->ty, memberReq->ty))
            {
                cJSON_Delete(mid_arr);
				free_o2pt(memberReq);
                cJSON_Delete(new_pc);
                return handle_error(o2pt, RSC_INVALID_CHILD_RESOURCETYPE, "invalid child resource type");
            }
        
			rsc = handle_onem2m_request(memberReq, target_rtnode);
			json = o2pt_to_json(memberReq);
            if (json)
            {
                cJSON_AddItemToArray(rsp, json);
            }
			if (memberReq->op != OP_DELETE && target_rtnode->ty == RT_CIN)
            {
				if (strcmp(target_rtnode->rn, "la"))
                {
                    logger("MAIN", LOG_LEVEL_DEBUG, "delete cin rtnode");
                    free_rtnode(target_rtnode);
                    target_rtnode = NULL;
                }
            }
            if (RAT == SP_RELATIVE && !isSpRelativeLocal(mid))
            {
                free_rtnode(target_rtnode);
                target_rtnode = NULL;
            }
        
            logger("O2M", LOG_LEVEL_DEBUG, "rsc : %d", rsc);
        }
        else
        {
            logger("O2M", LOG_LEVEL_DEBUG, "rtnode not found");
            if (RAT == SP_RELATIVE && !isSpRelativeLocal(mid))
            {
				cJSON_AddItemToArray(rsp, o2pt_to_json(memberReq));
            }
        }
        if (rsc == RSC_DELETED)
        {
            updated = true;
        }

		free_o2pt(memberReq);
    	memberReq = NULL;
    }
	if (updated && cJSON_IsObject(grp))
	{
		db_update_resource(grp, cJSON_GetObjectItem(grp, "ri")->valuestring, RT_GRP);
	}

	cJSON_Delete(mid_arr);

	o2pt->response_pc = new_pc;

	o2pt->rsc = RSC_OK;

	//free_o2pt(req_o2pt);
	//req_o2pt = NULL;
	return RSC_OK;
}

/**
 * Discover Resources based on Filter Criteria
 */

/* descendant_arr 아이템에서 URI를 추출한다. drt=2(unstructured)이면 ri_to_uri 변환. */
static char *get_uri_from_item(cJSON *item, int drt) {
	char *identifier = NULL;

	if (cJSON_IsString(item)) {
		identifier = item->valuestring;
	} else {
		/* {nm,typ,val} 형태 */
		cJSON *obj = cJSON_GetObjectItem(item, "obj");
		if (obj) {
			cJSON *uri = cJSON_GetObjectItem(obj, "uri");
			return uri->valuestring;
		} else {
			identifier = cJSON_GetObjectItem(item, "val")->valuestring;
		}
	}

	if (drt == DRT_STRUCTURED) {
		return identifier;
	} else {
		return ri_to_uri(identifier);
	}
}

/* ARP로 찾은 RTNode를 원본 descendant_arr과 동일한 포맷의 cJSON 아이템으로 빌드한다. */
static cJSON *build_arp_item(RTNode *node, int rcn, int drt) {
	const char *ri  = get_ri_rtnode(node);
	const char *uri = node->uri;
	const char *id_val = (drt == DRT_STRUCTURED) ? uri : ri;

	switch (rcn) {
	case RCN_DISCOVERY_RESULT_REFERENCES:
		return cJSON_CreateString(id_val);

	case RCN_CHILD_RESOURCE_REFERENCES:
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES: {
		cJSON *obj = cJSON_CreateObject();
		cJSON_AddStringToObject(obj, "nm",  node->rn);
		cJSON_AddNumberToObject(obj, "typ", node->ty);
		cJSON_AddStringToObject(obj, "val", id_val);
		return obj;
	}

	case RCN_CHILD_RESOURCES:
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCES: {
		/* {ri, pi, ty, obj} 포맷 */
		cJSON *wrapper = cJSON_CreateObject();
		cJSON_AddStringToObject(wrapper, "ri", ri ? ri : "");
		cJSON *pi = cJSON_GetObjectItem(node->obj, "pi");
		cJSON_AddStringToObject(wrapper, "pi", pi ? pi->valuestring : "");
		cJSON_AddNumberToObject(wrapper, "ty", node->ty);
		cJSON_AddItemToObject(wrapper, "obj", cJSON_Duplicate(node->obj, true));
		return wrapper;
	}

	default:
		return NULL;
	}
}

int discover_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode) {
	// discovery 할 필요가 없는 경우 먼저 걸러줌.
	
	if (check_privilege(o2pt, target_rtnode, ACOP_DISCOVERY) == -1 || target_rtnode->ty == RT_CIN)
	{
		make_response_body_retrieve(o2pt, target_rtnode, NULL, NULL);
		return RSC_OK;
	}
	
	if (!o2pt->fc)
	{
		logger("O2M", LOG_LEVEL_WARN, "Empty Filter Criteria");
		return RSC_BAD_REQUEST;
	}
	cJSON *arp = cJSON_GetObjectItem(o2pt->fc, "arp");
	
	char *arp_str = NULL;
	if (arp) {
		arp_str = strdup(arp->valuestring);
	}
	
	cJSON *descendant_arr = db_get_descendants(o2pt, target_rtnode, true);

	if (arp_str) {
		cJSON *filtered_arr = cJSON_CreateArray();
		cJSON *item = NULL;
		cJSON_ArrayForEach(item, descendant_arr) {
			char *uri = get_uri_from_item(item, o2pt->drt);
			if (!uri) continue;

			char arp_uri[1024];
			snprintf(arp_uri, sizeof(arp_uri), "%s/%s", uri, arp_str);
			RTNode *found_rtnode = find_rtnode(arp_uri);
			if (!found_rtnode || check_privilege(o2pt, found_rtnode, ACOP_DISCOVERY) == -1) {
				continue;
			}

			cJSON *result_item = build_arp_item(found_rtnode, o2pt->rcn, o2pt->drt);
			if (result_item) cJSON_AddItemToArray(filtered_arr, result_item);
		}
		cJSON_Delete(descendant_arr);
		descendant_arr = filtered_arr;
	}

	free(arp_str);
	make_response_body_retrieve(o2pt, target_rtnode, NULL, descendant_arr);

	return o2pt->rsc = RSC_OK;
}
// int discover_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
// {
// 	char *orig_to = NULL;
// 	logger("MAIN", LOG_LEVEL_DEBUG, "Discover Resource %s", o2pt->to);
// 	cJSON *fc = o2pt->fc;
// 	cJSON *pjson = NULL, *pjson2 = NULL;
// 	cJSON *acpi_obj = NULL;
// 	cJSON *root = cJSON_CreateObject();
// 	cJSON *uril = NULL, *list = NULL;
// 	cJSON *json = NULL;

// 	int lSize = 0;
// 	if (check_privilege(o2pt, target_rtnode, ACOP_DISCOVERY) == -1)
// 	{
// 		uril = cJSON_CreateArray();
// 		cJSON_AddItemToObject(root, "m2m:uril", uril);
// 		o2pt->response_pc = root;
// 		return RSC_OK;
// 	}

// 	if (!o2pt->fc)
// 	{
// 		logger("O2M", LOG_LEVEL_WARN, "Empty Filter Criteria");
// 		return RSC_BAD_REQUEST;
// 	}
// 	orig_to = o2pt->to;
// 	o2pt->to = strdup(target_rtnode->uri);

	// list = db_get_filter_criteria(o2pt);
	// if (!list)
	// {
	// 	free(o2pt->to);
	// 	o2pt->to = orig_to;
	// 	cJSON_Delete(root);
	// 	return handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "DB discovery fail");
	// }
	// list = filter_discovery_candidates(o2pt, list);
	// lSize = cJSON_GetArraySize(list);
	// cJSON *lim_obj = cJSON_GetObjectItem(fc, "lim");
	// cJSON *ofst_obj = cJSON_GetObjectItem(fc, "ofst");
	// int lim = INT_MAX;
	// int ofst = 0;
	// if (lim_obj)
	// {
	// 	lim = cJSON_GetNumberValue(lim_obj);
	// }
	// else
	// {
	// 	lim = DEFAULT_DISCOVERY_LIMIT;
	// }
	// if (ofst_obj)
	// {
	// 	ofst = cJSON_GetNumberValue(ofst_obj);
	// }

// 	if (lSize > lim)
// 	{
// 		logger("O2M", LOG_LEVEL_DEBUG, "limit exceeded");
// 		cJSON_DeleteItemFromArray(list, lSize - 1);
// 		o2pt->cnst = CS_PARTIAL_CONTENT;
// 		o2pt->cnot = ofst + lim;
// 	}

// 	if (o2pt->rcn == RCN_CHILD_RESOURCE_REFERENCES)
// 	{
// 		cJSON *rrl = cJSON_AddObjectToObject(root, "m2m:rrl");
// 		cJSON_AddItemToObject(rrl, "rrf", list);
// 	}
// 	else
// 	{
// 		cJSON *uril = cJSON_CreateArray();
// 		cJSON_ArrayForEach(pjson, list)
// 		{
// 			cJSON_AddItemToArray(uril, cJSON_GetObjectItem(pjson, "val"));
// 		}
// 		cJSON_AddItemToObject(root, "m2m:uril", uril);
// 	}

// 	o2pt->response_pc = root;
// 	free(o2pt->to);
// 	o2pt->to = orig_to;

// 	return o2pt->rsc = RSC_OK;
// }

int notify_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	cJSON *sgn = cJSON_GetObjectItem(o2pt->request_pc, "m2m:sgn");
	cJSON *vrq = cJSON_GetObjectItem(sgn, "vrq");
	if (vrq && vrq->type == cJSON_True)
	{
		logger("O2M", LOG_LEVEL_DEBUG, "verification request");
		if (check_privilege(o2pt, target_rtnode, ACOP_NOTIFY) == -1)
		{
			return o2pt->rsc = RSC_SUBSCRIPTION_CREATOR_HAS_NO_PRIVILEGE;
		}
		else
		{
			return o2pt->rsc = RSC_OK;
		}
	}

	if (check_privilege(o2pt, target_rtnode, ACOP_NOTIFY) != 0)
	{
		return handle_error(o2pt, RSC_ORIGINATOR_HAS_NO_PRIVILEGE, "permission denied");
	}
	requestToResource(o2pt, target_rtnode);
	o2pt->rsc = RSC_OK;
}


// Helper forward declaration (definition is below)
static int sub_has_net(cJSON *subContainer, int event_net);
int notify_via_sub(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	char *tobj_dbg = (target_rtnode && target_rtnode->obj) ? cJSON_PrintUnformatted(target_rtnode->obj) : NULL;
	logger("O2M", LOG_LEVEL_DEBUG, "Target OBJ = %s", tobj_dbg ? tobj_dbg : "(null)");
	free(tobj_dbg);
	logger("O2M", LOG_LEVEL_DEBUG, "Notify via SUB [%s]", target_rtnode->uri);
	cJSON *pjson = NULL;
	NodeList *del = NULL;
	NodeList *node = NULL;

	if (!target_rtnode)
	{
		logger("O2M", LOG_LEVEL_ERROR, "target_rtnode is NULL");
		return -1;
	}
	if (o2pt->ty == RT_SUB && (o2pt->op == OP_CREATE || o2pt->op == OP_UPDATE))
	{
		logger("O2M", LOG_LEVEL_DEBUG, "skip sub notification");
		return 1;
	}

	/*if (target_rtnode->ty != RT_SUB)
	{
		if (!target_rtnoede->parent) {
			if (target_rtnode->parent->sub_cnt == 0){
				return 1;
			}
			else {
				net = NET_DELETE_OF_DIRECT_CHILD_RESOURCE;
			}
		}
		return 1;
	}*/

	int net = NET_NONE;

	switch (o2pt->op)
	{
	case OP_CREATE:
		net = NET_CREATE_OF_DIRECT_CHILD_RESOURCE;
		break;
	case OP_UPDATE:
		net = NET_UPDATE_OF_RESOURCE;
		break;
	case OP_DELETE:
		if (target_rtnode->ty == RT_SUB) {
			net = NET_DELETE_OF_RESOURCE;
		} else {
			if (target_rtnode->parent && target_rtnode->parent->sub_cnt != 0)
				net = NET_DELETE_OF_DIRECT_CHILD_RESOURCE;
		}
		break;
	default:
		net = NET_NONE;
		break;
	}
	logger("O2M", LOG_LEVEL_DEBUG, "Net : %d", net);
	cJSON *noti_cjson, *sgn, *nev, *nct, *exc;
	noti_cjson = cJSON_CreateObject();
	cJSON_AddItemToObject(noti_cjson, "m2m:sgn", sgn = cJSON_CreateObject());
	cJSON_AddItemToObject(sgn, "nev", nev = cJSON_CreateObject());
	cJSON_AddNumberToObject(nev, "net", net);


	if (net == NET_CREATE_OF_DIRECT_CHILD_RESOURCE || net == NET_UPDATE_OF_RESOURCE)
	{
		if (target_rtnode && target_rtnode->sub_cnt > 0){
			node = target_rtnode->subs;
		}
	}
	else if(net == NET_DELETE_OF_DIRECT_CHILD_RESOURCE){
		if (target_rtnode->parent && target_rtnode->parent->sub_cnt > 0){
			node = target_rtnode->parent->subs;
		}
	}

	while (node)
	{
		char *sobj_dbg = (node->rtnode && node->rtnode->obj) ? cJSON_PrintUnformatted(node->rtnode->obj) : NULL;
		logger("O2M", LOG_LEVEL_DEBUG, "SUB OBJ = %s", sobj_dbg ? sobj_dbg : "(null)");
		free(sobj_dbg);
		if (!isAptEnc(o2pt, target_rtnode, node->rtnode))
		{
			logger("O2M", LOG_LEVEL_DEBUG, "skip notification");
			node = node->next;
			continue;
		}

        // IMPORTANT: Do not send notifications for events that are not subscribed via enc.net.
        // This prevents unrelated net=3 notifications from overwriting net=8 missing-data notifications.
        if (!sub_has_net(node->rtnode->obj, net)) {
            logger("O2M", LOG_LEVEL_DEBUG, "skip sub notification (net=%d not subscribed)", net);
            node = node->next;
            continue;
        }

        cJSON *subContainer = node->rtnode->obj;
        cJSON *subWrapped = cJSON_GetObjectItem(subContainer, "m2m:sub");
        if (subWrapped && cJSON_IsObject(subWrapped)) {
            subContainer = subWrapped;
        }
        cJSON *enc = cJSON_GetObjectItem(subContainer, "enc");
		exc = cJSON_GetObjectItem(node->rtnode->obj, "exc");
		{
			char *sur = make_subscription_reference(get_ri_rtnode(node->rtnode));
			cJSON_AddStringToObject(sgn, "sur", sur ? sur : node->rtnode->uri);
			free(sur);
		}

		if (node->rtnode->obj && (nct = cJSON_GetObjectItem(node->rtnode->obj, "nct")))
		{
			cJSON_DeleteItemFromObject(nev, "rep");
			logger("O2M", LOG_LEVEL_DEBUG, "nct : %d", nct->valueint);
			switch (nct->valueint)
			{
			case 0:
			case NCT_ALL_ATTRIBUTES:
			cJSON_AddItemToObject(nev, "rep", cJSON_Duplicate(o2pt->response_pc, true));
				break;
			case NCT_MODIFIED_ATTRIBUTES:
				cJSON_AddItemToObject(nev, "rep", cJSON_Duplicate(o2pt->request_pc, true));
				break;
			case NCT_RESOURCE_ID:
				cJSON_AddItemToObject(nev, "rep", pjson = cJSON_CreateObject());
				cJSON_AddItemToObject(pjson, "m2m:uri", cJSON_CreateString(target_rtnode->uri));
				break;
			case NCT_TRIGGER_PAYLOAD:
				break;
			case NCT_TIMESERIES_NOTIFICATION:
				break;
			}
		}

		if ((pjson = cJSON_GetObjectItem(node->rtnode->obj, "cr")))
		{
			cJSON_AddItemToObject(sgn, "cr", cJSON_Duplicate(pjson, true));
		}

        cJSON *net_obj = NULL;
        if (enc) {
            net_obj = cJSON_GetObjectItem(enc, "net");
        }

		if (net_obj)
		{
			cJSON_ArrayForEach(pjson, net_obj)
			{
				if (pjson->valueint == net)
				{
					char *noti_dbg = cJSON_Print(noti_cjson);
		logger("O2M", LOG_LEVEL_DEBUG, "notify to nu \n%s", noti_dbg ? noti_dbg : "(null)");
		free(noti_dbg);
					logger("O2M", LOG_LEVEL_DEBUG, "o2pt->response_pc: %p", o2pt->response_pc);
					notify_to_nu(node->rtnode, noti_cjson, net);
					if (exc)
						cJSON_SetNumberValue(exc, exc->valueint - 1);
					break;
				}
			}
		}
		cJSON_DeleteItemFromObject(sgn, "sur");
		cJSON_DeleteItemFromObject(sgn, "cr");

		if (exc)
		{
			logger("O2M", LOG_LEVEL_DEBUG, "exc : %d", exc->valueint);
			if (exc->valueint == 0)
			{
				del = node;
				node = node->next;
				logger("O2M", LOG_LEVEL_DEBUG, "deleting [%s]", del->uri);
#if MONO_THREAD == 0
				pthread_mutex_lock(&main_lock);
#endif
				delete_process(o2pt, del->rtnode);
				logger("O2M", LOG_LEVEL_DEBUG, "delete_process done [%s]", del->uri);
				db_delete_onem2m_resource(del->rtnode);
#if MONO_THREAD == 0
				pthread_mutex_unlock(&main_lock);
#endif
				logger("O2M", LOG_LEVEL_DEBUG, "db_delete_onem2m_resource done");
				free_rtnode(del->rtnode);
				free_nodelist(del);
				del = NULL;
				continue;
			}
			else
			{
				db_update_resource(node->rtnode->obj, get_ri_rtnode(node->rtnode), node->rtnode->ty);
			}
		}
		node = node->next;
	}
	node = NULL;

	if (net == NET_DELETE_OF_RESOURCE && target_rtnode->ty == RT_SUB)
	{
		// TS-0001 9.6.8/TS-0004 7.5.1.2.4: subscription deletion is notified to
		// subscriberURI (if configured); sur/sud belong to m2m:sgn (TS-0004 6.3.5.13)
		cJSON *su = cJSON_GetObjectItem(target_rtnode->obj, "su");
		if (su && cJSON_IsString(su) && su->valuestring)
		{
			logger("O2M", LOG_LEVEL_DEBUG, "notify delete sub");
			{
				char *sur = make_subscription_reference(get_ri_rtnode(target_rtnode));
				cJSON_AddItemToObject(sgn, "sur", cJSON_CreateString(sur ? sur : target_rtnode->uri));
				free(sur);
			}
			cJSON_AddItemToObject(sgn, "sud", cJSON_CreateBool(true));
			send_verification_request(o2pt->to, su->valuestring, noti_cjson);
			cJSON_DeleteItemFromObject(sgn, "sud");
			cJSON_DeleteItemFromObject(sgn, "sur");
		}
	}
	cJSON_Delete(noti_cjson);

	return 1;
}

static void notify_delete_of_resource(RTNode *rtnode)
{
	if (!rtnode || !rtnode->obj || rtnode->ty == RT_SUB || rtnode->sub_cnt <= 0)
	{
		return;
	}

	oneM2MPrimitive rep_o2pt = {0};
	NodeList *node = rtnode->subs;

	while (node)
	{
		RTNode *sub_rtnode = node->rtnode;
		node = node->next;
		if (!sub_rtnode || !sub_rtnode->obj || !sub_has_net(sub_rtnode->obj, NET_DELETE_OF_RESOURCE))
		{
			continue;
		}

		cJSON *noti_cjson = cJSON_CreateObject();
		cJSON *sgn = cJSON_CreateObject();
		cJSON *nev = cJSON_CreateObject();
		cJSON *pjson = NULL;
		cJSON_AddItemToObject(noti_cjson, "m2m:sgn", sgn);
		cJSON_AddItemToObject(sgn, "nev", nev);
		cJSON_AddNumberToObject(nev, "net", NET_DELETE_OF_RESOURCE);

		pjson = cJSON_GetObjectItem(sub_rtnode->obj, "nct");
		if (pjson && pjson->valueint == NCT_RESOURCE_ID)
		{
			cJSON *rep = cJSON_CreateObject();
			cJSON_AddItemToObject(rep, "m2m:uri", cJSON_CreateString(rtnode->uri));
			cJSON_AddItemToObject(nev, "rep", rep);
		}
		else
		{
			if (!rep_o2pt.response_pc)
			{
				rep_o2pt.rcn = RCN_ATTRIBUTES;
				make_response_body(&rep_o2pt, rtnode);
			}
			if (rep_o2pt.response_pc)
			{
				cJSON_AddItemToObject(nev, "rep", cJSON_Duplicate(rep_o2pt.response_pc, true));
			}
		}

		char *sur = make_subscription_reference(get_ri_rtnode(sub_rtnode));
		cJSON_AddStringToObject(sgn, "sur", sur ? sur : sub_rtnode->uri);
		free(sur);

		if ((pjson = cJSON_GetObjectItem(sub_rtnode->obj, "cr")))
		{
			cJSON_AddItemToObject(sgn, "cr", cJSON_Duplicate(pjson, true));
		}

		notify_to_nu(sub_rtnode, noti_cjson, NET_DELETE_OF_RESOURCE);
		cJSON_Delete(noti_cjson);
	}

	if (rep_o2pt.response_pc)
	{
		cJSON_Delete(rep_o2pt.response_pc);
	}
}

/**
 * @brief Remove the `at` entry (if any) matching `csi` from `resource_obj`.
 *        Used to drop a cached announce target once it is known to be stale.
 */
static void remove_at_entry_for_csi(cJSON *resource_obj, const char *csi)
{
	cJSON *at = cJSON_GetObjectItem(resource_obj, "at");
	if (!at)
		return;
	size_t csi_len = strlen(csi);
	cJSON *item = NULL;
	cJSON_ArrayForEach(item, at)
	{
		if (cJSON_IsString(item) && item->valuestring &&
			!strncmp(item->valuestring, csi, csi_len) && item->valuestring[csi_len] == '/')
		{
			cJSON_DetachItemViaPointer(at, item);
			cJSON_Delete(item);
			break;
		}
	}
}

// Base for an announcement to the Hosting CSE itself: our own <CSEBase>
static int create_self_annc_base(char *target_csi, char **base_url)
{
	(void)target_csi;
	*base_url = strdup("/" CSE_BASE_RI "/" CSE_BASE_NAME);
	return 0;
}

/**
 * creating remote annc
 * @param parent_rtnode parent resource node
 * @param obj resource object
 * @param at announceTo string
 *
 * */
char *create_remote_annc(oneM2MPrimitive *o2pt, RTNode *parent_rtnode, cJSON *obj, char *at)
{
	char buf[256] = {0};

	int ty = cJSON_GetObjectItem(obj, "ty")->valueint;
	ResourceAddressingType RAT = checkResourceAddressingType(at);
	char *parent_target = NULL;
	char *target_csi = NULL;
	RTNode *anchor_rtnode = NULL;
	bool target_from_cache = false;
	int (*create_base)(char *, char **) = NULL;
#if CSE_RVI < RVI_3
	create_base = create_remote_csra;
#endif
#if CSE_RVI >= RVI_3
	create_base = o2pt->rvi >= RVI_3 ? create_remote_cba : create_remote_csra;
#endif

	// check trail slash
	if (at[strlen(at) - 1] == '/')
	{
		at[strlen(at) - 1] = '\0';
	}

	// Check uri or csi
	if (RAT == ABSOLUTE) {
		char *ptr = strchr(at+2, '/');
		ptr = strchr(ptr+1,'/');
		if (ptr) {
			parent_target = strdup(at);
			target_csi = strdup(at);
			strtok_r(target_csi+2, "/", &ptr);
		} else if (isSPIDLocal(at)) {
			target_csi = strdup(strchr(at+2, '/'));
		} else {
			target_csi = strdup(at);
		}
	} else if(RAT == SP_RELATIVE) {
		target_csi = strdup(at);
		char *ptr = strchr(at+1, '/');
		if (ptr) {
			parent_target = strdup(at);
			strtok_r(target_csi+1, "/", &ptr);
		}
	} else {
		return NULL;
	}

	if (RAT != SP_RELATIVE)
	{
		// ABSOLUTE targets are addressed by the caller directly; no cache/repair applies.
		free(parent_target);
		free(target_csi);
		return NULL;
	}

	// Announcement to the Hosting CSE itself: the annc goes directly under our <CSEBase>
	bool to_self = isSpRelativeLocal(target_csi);
	if (to_self)
		create_base = create_self_annc_base;

	// R2 only: announcing a <remoteCSE> itself skips the base lookup. create_remote_csra()
	// announces a <remoteCSE> (through the neighbor), so looking up a base here would recurse.
	if (parent_target == NULL && ty == RT_CSR && create_base == create_remote_csra)
	{
		char to[512];
		snprintf(to, sizeof(to), "%s/-", target_csi);
		parent_target = strdup(to);
	}

	// at is csi
	if (parent_target == NULL)
	{
		// check parent resource has announced
		cJSON *pjson = NULL;
		cJSON *pat = cJSON_GetObjectItem(parent_rtnode->obj, "at");
		cJSON_ArrayForEach(pjson, pat)
		{
			if (!strncmp(pjson->valuestring, target_csi, strlen(target_csi)) && pjson->valuestring[strlen(target_csi)] == '/')
			{
				parent_target = strdup(pjson->valuestring);
				anchor_rtnode = parent_rtnode;
				target_from_cache = true;
				break;
			}
		}
		// if parent resource has not announced, and parent resource is cb, then create the base.
		if (parent_target == NULL && parent_rtnode == rt->cb) {
			if (create_base(target_csi, &parent_target) == -1)
			{
				logger("UTIL", LOG_LEVEL_ERROR, "annc base can't create");
				free(target_csi);
				return NULL;
			}
			anchor_rtnode = rt->cb;
		}
	}

	// at is csi and parent has not announced
	if (parent_target == NULL)
	{
		// if obj is CIN, TSI, FCIN, then need to announce parent resource first
		if (ty == RT_CIN || ty == RT_TSI || ty == RT_FCIN)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "can't create annc for CIN, TSI, FCIN without parent resource announced");
			free(target_csi);
			return NULL;
		}

		// check the base has been announced
		cJSON *pjson = NULL;
		cJSON *cat = cJSON_GetObjectItem(rt->cb->obj, "at");
		cJSON_ArrayForEach(pjson, cat)
		{
			if (!strncmp(pjson->valuestring, target_csi, strlen(target_csi)) && pjson->valuestring[strlen(target_csi)] == '/')
			{
				parent_target = strdup(pjson->valuestring);
				anchor_rtnode = rt->cb;
				target_from_cache = true;
				break;
			}
		}

		if (parent_target == NULL) {
			if (create_base(target_csi, &parent_target) == -1)
			{
				logger("UTIL", LOG_LEVEL_ERROR, "annc base can't create");
				free(target_csi);
				return NULL;
			}
			anchor_rtnode = rt->cb;
		}
	}

	RTNode *csr = to_self ? NULL : find_csr_rtnode_by_uri(at);
	if (!csr && !to_self)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "at target not found");
		free(parent_target);
		free(target_csi);
		return NULL;
	}

	char *result = NULL;
	bool repair_attempted = false;

	for (;;)
	{
		oneM2MPrimitive *annc_o2pt = (oneM2MPrimitive *)calloc(sizeof(oneM2MPrimitive), 1);
		annc_o2pt->fr = strdup("/" CSE_BASE_RI);
		annc_o2pt->to = strdup(parent_target);
		annc_o2pt->op = OP_CREATE;
		annc_o2pt->ty = ty + 10000;
		annc_o2pt->rqi = strdup("create-annc");
		annc_o2pt->rvi = CSE_RVI;

		cJSON *root = cJSON_CreateObject();
		cJSON *annc = cJSON_CreateObject();
		char annc_key_buf[128];
		const char *annc_key = get_annc_resource_key(obj, ty, annc_key_buf, sizeof(annc_key_buf));
		cJSON_AddItemToObject(root, annc_key, annc);
		// lnk: SP-relative unstructured ID of the original resource
		snprintf(buf, sizeof(buf), "/%s/%s", CSE_BASE_RI, cJSON_GetObjectItem(obj, "ri")->valuestring);
		cJSON_AddItemToObject(annc, "lnk", cJSON_CreateString(buf));

		// Mandatory-Announced + Optionally-Announced (aa) attributes.
		if (build_annc_attrs(annc, obj, ty) != 0)
		{
			logger("UTIL", LOG_LEVEL_ERROR, "invalid attribute in aa");
			free_o2pt(annc_o2pt);
			cJSON_Delete(root);
			break;
		}

		// announcementSyncType (ast) is an R4 attribute: never announce it below R4
		bool annc_ast = false;
#if CSE_RVI >= RVI_4
		annc_ast = (o2pt->rvi >= RVI_4);
#endif
		if (!annc_ast)
			cJSON_DeleteItemFromObject(annc, "ast");

		annc_o2pt->request_pc = root;
		annc_o2pt->isForwarding = true;
		int rsc = send_onem2m_request(annc_o2pt, parent_target);

		if (rsc < 4000)
		{
			cJSON *annc_obj = cJSON_GetObjectItem(annc_o2pt->response_pc, annc_key);
			cJSON *annc_ri = annc_obj ? cJSON_GetObjectItem(annc_obj, "ri") : NULL;
			if (cJSON_IsString(annc_ri) && annc_ri->valuestring)
			{
				char out_buf[256];
				snprintf(out_buf, sizeof(out_buf), "%s/%s", target_csi, annc_ri->valuestring);
				result = strdup(out_buf);
			}
			else
			{
				logger("UTIL", LOG_LEVEL_ERROR, "annc created but `%s/ri` missing in the response", annc_key);
			}
			free_o2pt(annc_o2pt);
			break;
		}

		/*
		*	Todo: Implement conflict resolution logic completly.
		*	Currently, if a conflict occurs, we try to discover the existing resource by its lnk. (not using fc)
		*/
		if (rsc == RSC_CONFLICT)
		{
			char *existing_ri = discover_ri_by_lnk(csr, parent_target, ty + 10000, buf);
			free_o2pt(annc_o2pt);
			if (existing_ri)
			{
				char out_buf[256];
				snprintf(out_buf, sizeof(out_buf), "%s/%s", target_csi, existing_ri);
				result = strdup(out_buf);
				free(existing_ri);
			}
			else
			{
				logger("UTIL", LOG_LEVEL_ERROR, "annc conflict but existing resource not found via discovery");
			}
			break;
		}

		if (rsc == RSC_NOT_FOUND && target_from_cache && !repair_attempted)
		{
			// The cached anchor target is stale (deleted remotely, cache desync, ...).
			// Repair it and retry once.
			repair_attempted = true;
			free_o2pt(annc_o2pt);
			free(parent_target);
			parent_target = NULL;

			if (anchor_rtnode == rt->cb)
			{
				remove_at_entry_for_csi(rt->cb->obj, target_csi);
				db_update_resource(rt->cb->obj, CSE_BASE_RI, RT_CSE);
				if (create_base(target_csi, &parent_target) == -1)
				{
					logger("UTIL", LOG_LEVEL_ERROR, "annc base repair failed");
					break;
				}
				target_from_cache = false;
				continue;
			}

			char *new_addr = create_remote_annc(o2pt, anchor_rtnode->parent, anchor_rtnode->obj, at);
			if (new_addr)
			{
				remove_at_entry_for_csi(anchor_rtnode->obj, target_csi);
				cJSON *anchor_at = cJSON_GetObjectItem(anchor_rtnode->obj, "at");
				if (!anchor_at)
				{
					anchor_at = cJSON_CreateArray();
					cJSON_AddItemToObject(anchor_rtnode->obj, "at", anchor_at);
				}
				cJSON_AddItemToArray(anchor_at, cJSON_CreateString(new_addr));
				db_update_resource(anchor_rtnode->obj, get_ri_rtnode(anchor_rtnode), anchor_rtnode->ty);
				parent_target = strdup(new_addr);
				free(new_addr);
				target_from_cache = false;
				continue;
			}

			// Parent repair failed outright: the stale record is unrecoverable for
			// this csi, so drop it. CIN/TSI/FCIN have no fallback (they require a
			// real announced parent); everything else can attach directly under the base.
			remove_at_entry_for_csi(anchor_rtnode->obj, target_csi);
			db_update_resource(anchor_rtnode->obj, get_ri_rtnode(anchor_rtnode), anchor_rtnode->ty);

			if (ty == RT_CIN || ty == RT_TSI || ty == RT_FCIN)
			{
				logger("UTIL", LOG_LEVEL_ERROR, "parent annc repair failed, no base fallback for this type");
				break;
			}

			if (create_base(target_csi, &parent_target) == -1)
			{
				logger("UTIL", LOG_LEVEL_ERROR, "base fallback after repair failure also failed");
				break;
			}
			anchor_rtnode = rt->cb;
			target_from_cache = false;
			continue;
		}

		logger("UTIL", LOG_LEVEL_ERROR, "Creation failed (rsc %d)", rsc);
		free_o2pt(annc_o2pt);
		break;
	}

	free(parent_target);
	free(target_csi);
	return result;
}

/**
 * @brief Send a CSE-originated request to an SP-relative `target`: processed
 *        locally when it addresses this CSE (e.g. announcement to the Hosting
 *        CSE itself), forwarded to the next-hop CSE otherwise.
 * @return response status code, also stored in o2pt->rsc
 */
int send_onem2m_request(oneM2MPrimitive *o2pt, char *target)
{
	if (isSpRelativeLocal(target))
	{
		o2pt->isForwarding = false;
		if (o2pt->rcn == 0)
			o2pt->rcn = RCN_ATTRIBUTES;
		route(o2pt);
		return o2pt->rsc;
	}
	return forwarding_onem2m_resource(o2pt, find_csr_rtnode_by_uri(target));
}

/**
 * @brief forward oneM2M resource to remote CSE\nreturn stored in o2pt
 * @param o2pt oneM2M request primitive
 * @param target_rtnode target csr
 * @return int result code
 */
int forwarding_onem2m_resource(oneM2MPrimitive *o2pt, RTNode *target_rtnode)
{
	Protocol protocol = 0;
	char *host = NULL;
	int port = 0;
	char *path = NULL;
	char buf[256] = {0};

	if (!target_rtnode)
	{
		logger("O2M", LOG_LEVEL_ERROR, "Forwarding: no next-hop CSR for to=%s", o2pt->to ? o2pt->to : "-");
		return o2pt->rsc = RSC_NOT_FOUND;
	}

	if (target_rtnode->ty != RT_CSR)
	{
		logger("O2M", LOG_LEVEL_ERROR, "target_rtnode is not CSR");
		return o2pt->rsc = RSC_NOT_FOUND;
	}

	logger("O2M", LOG_LEVEL_DEBUG, "Forwarding: op=%d to=%s fr=%s via CSR %s (csi %s)",
		   o2pt->op, o2pt->to ? o2pt->to : "-", o2pt->fr ? o2pt->fr : "-",
		   target_rtnode->uri ? target_rtnode->uri : "-",
		   cJSON_GetObjectItem(target_rtnode->obj, "csi") ? cJSON_GetObjectItem(target_rtnode->obj, "csi")->valuestring : "-");

	if (checkResourceAddressingType(o2pt->fr) == CSE_RELATIVE)
	{
		sprintf(buf, "/%s/%s", CSE_BASE_RI, o2pt->fr);
		free(o2pt->fr);
		o2pt->fr = strdup(buf);
	}

	cJSON *csr = target_rtnode->obj;
	cJSON *poa_list = cJSON_GetObjectItem(csr, "poa");
	cJSON *poa = NULL;
	cJSON_ArrayForEach(poa, poa_list)
	{
		if (parsePoa(poa->valuestring, &protocol, &host, &port, &path) == -1)
		{
			logger("O2M", LOG_LEVEL_ERROR, "poa parse error");
			continue;
		}
		if (protocol == PROT_HTTP)
		{
			http_forwarding(o2pt, host, port);
		}
#ifdef ENABLE_MQTT
		else if (protocol == PROT_MQTT)
		{
				mqtt_forwarding(o2pt, host, port, csr);
		}
#endif

#ifdef ENABLE_COAP
		else if (protocol == PROT_COAP || protocol == PROT_COAPS)
		{
				coap_forwarding(o2pt, protocol, host, port);
		}
#endif
		free(host);
		free(path);

		if (o2pt->rsc != RSC_TARGET_NOT_REACHABLE)
		{
			logger("O2M", LOG_LEVEL_DEBUG, "forwarding success");
			break;
		}
	}

	if (o2pt->rsc == RSC_TARGET_NOT_REACHABLE)
	{
		logger("O2M", LOG_LEVEL_ERROR, "forwarding target not reachable");
		return o2pt->rsc;
	}

	return o2pt->rsc;
}

// Helper: SUB objects may be stored either as a plain object or wrapped in {"m2m:sub":{...}}.
// Return true if sub's enc.net contains `event_net`.
static int sub_has_net(cJSON *subContainer, int event_net) {
    if (!subContainer) return 0;

    cJSON *subObj = cJSON_GetObjectItem(subContainer, "m2m:sub");
    if (subObj && cJSON_IsObject(subObj)) {
        subContainer = subObj;
    }

    cJSON *enc = cJSON_GetObjectItem(subContainer, "enc");
    if (!enc) return 0;

    cJSON *netArr = cJSON_GetObjectItem(enc, "net");
    if (!netArr || !cJSON_IsArray(netArr)) return 0;

    cJSON *v = NULL;
    cJSON_ArrayForEach(v, netArr) {
        if (v && cJSON_IsNumber(v) && (int)v->valuedouble == event_net) {
            return 1;
        }
    }

    return 0;
}
