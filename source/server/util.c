#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <time.h>
#include <math.h>
#include <ctype.h>
#include <limits.h>
#include <sys/timeb.h>
#include <sys/ioctl.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <net/if.h>

#include "onem2m.h"
#include "util.h"
#include "logger.h"
#include "httpd.h"
#include "onem2mTypes.h"
#include "config.h"
#include "dbmanager.h"
#include "monitor.h"
#include "jsonparser.h"
#include "mqttClient.h"
#include "coap.h"
#include "sdt.h"


#include "websocket/websocket_server.h"

extern ResourceTree* rt;
extern cJSON* ATTRIBUTES;
extern pthread_mutex_t main_lock;

static void sanitize_fcnt_response(cJSON *copy) {
	cJSON_DeleteItemFromObject(copy, "_sn");
	cJSON *oref_item = cJSON_GetObjectItem(copy, "oref");
	if (oref_item) {
		cJSON *or_copy = cJSON_Duplicate(oref_item, 1);
		cJSON_DeleteItemFromObject(copy, "oref");
		cJSON_AddItemToObject(copy, "or", or_copy);
	}
}

static const char* get_fcnt_response_key(cJSON *fcnt_obj, ResourceType ty) {
	cJSON *cnd = cJSON_GetObjectItem(fcnt_obj, "cnd");
	if (cnd && cJSON_IsString(cnd)) {
		SDTDef *def = sdt_find_by_cnd(cnd->valuestring);
		if (def && def->type) return def->type;
	}
	return get_resource_key(ty);
}

/**
 * @brief Response key for a <flexContainer> or its announced variant. The announced
 *        variant is "<specialization>Annc", which has to be composed, so the caller
 *        provides the buffer.
 */
static const char* fcnt_key(cJSON *obj, ResourceType ty, char *buf, size_t buflen) {
	if (ty == RT_FCNTA)
		return get_annc_resource_key(obj, ty, buf, buflen);
	return get_fcnt_response_key(obj, ty);
}

static const char* get_fcin_response_key(cJSON *parent_fcnt_obj) {
	cJSON *cnd = parent_fcnt_obj ? cJSON_GetObjectItem(parent_fcnt_obj, "cnd") : NULL;
	if (cnd && cJSON_IsString(cnd)) {
		SDTDef *def = sdt_find_by_cnd(cnd->valuestring);
		if (def && def->type) {
			char inst_type[128];
			snprintf(inst_type, sizeof(inst_type), "%sInst", def->type);
			SDTDef *inst_def = sdt_find_by_type(inst_type);
			if (inst_def && inst_def->type) return inst_def->type;
		}
	}
	return get_resource_key(RT_FCIN);
}

static void flatten_fcnt_response(cJSON *fcnt_obj) {
	cJSON *custom = cJSON_DetachItemFromObject(fcnt_obj, "custom_attrs");
	if (custom && cJSON_IsObject(custom)) {
		cJSON *item = custom->child;
		while (item) {
			cJSON *next = item->next;
			if (item->string) {
				cJSON_DetachItemViaPointer(custom, item);
				cJSON_AddItemToObject(fcnt_obj, item->string, item);
			}
			item = next;
		}
	}
	if (custom) cJSON_Delete(custom);
	sanitize_fcnt_response(fcnt_obj);
}

/**
 * @brief get uri of resource with ri
 * @param ri resource identifier
 * @return uri or NULL
 */
char* ri_to_uri(char* ri)
{
	char* uri = NULL;
	RTNode* rtnode = find_rtnode_by_ri(ri);

	if (rtnode)
	{
		uri = rtnode->uri;
	}

	return uri;
}

int net_to_bit(cJSON* net)
{
	int ret = 0;
	cJSON* pjson = NULL;

	cJSON_ArrayForEach(pjson, net)
	{
		int exp = atoi(pjson->valuestring);
		if (exp > 0)
			ret = (ret | (int)pow(2, exp - 1));
	}

	return ret;
}

// TODO - move to http.c
ResourceType http_parse_object_type(header_t* headers)
{
	char* content_type = search_header(headers, "content-type");
	if (!content_type)
		return RT_MIXED;
	char* str_ty = strstr(content_type, "ty=");
	if (!str_ty)
		return RT_MIXED;
	int object_type = atoi(str_ty + 3);

	ResourceType ty;

	switch (object_type)
	{
	case 1:
		ty = RT_ACP;
		break;
	case 2:
		ty = RT_AE;
		break;
	case 3:
		ty = RT_CNT;
		break;
	case 4:
		ty = RT_CIN;
		break;
	case 5:
		ty = RT_CSE;
		break;
	case 9:
		ty = RT_GRP;
		break;
	case 14:
		ty = RT_NOD;
		break;
	case 16:
		ty = RT_CSR;
		break;
	case 23:
		ty = RT_SUB;
		break;
	case 28:
		ty = RT_FCNT;
		break;
	case 58:
		ty = RT_FCIN;
	case 29:
		ty = RT_TS;
		break;
	case 30:
		ty = RT_TSI;
		break;
	case 10001:
		ty = RT_ACPA;
		break;
	case 10002:
		ty = RT_AEA;
		break;
	case 10003:
		ty = RT_CNTA;
		break;
	case 10004:
		ty = RT_CINA;
		break;
	case 10005:
		ty = RT_CBA;
		break;
	case 10016:
		ty = RT_CSRA;
		break;
	case 10009:
		ty = RT_GRPA;
		break;
	case 10028:
		ty = RT_FCNTA;
		break;
	case 10029:
		ty = RT_TSA;
		break;
	default:
		ty = RT_MIXED;
		break;
	}

	return ty;
}

// TODO - move to coap?
ResourceType coap_parse_object_type(int object_type)
{
	ResourceType ty;

	switch (object_type)
	{
	case 1:
	case 49:
		ty = RT_ACP;
		break;
	case 2:
	case 50:
		ty = RT_AE;
		break;
	case 3:
	case 51:
		ty = RT_CNT;
		break;
	case 4:
	case 52:
		ty = RT_CIN;
		break;
	case 5:
	case 53:
		ty = RT_CSE;
		break;
	case 9:
	case 57:
		ty = RT_GRP;
		break;
	case 14:
		ty = RT_NOD;
		break;
	case 16:
	case 64:
		ty = RT_CSR;
		break;
	case 23:
	case 71:
		ty = RT_SUB;
		break;
	case 28:
	case 76:
		ty = RT_FCNT;
		break;
	case 58:
	case 106:
		ty = RT_FCIN;
	case 29:
	case 77:
		ty = RT_TS;
		break;
	case 30:
	case 78:
		ty = RT_TSI;
		break;
	default:
		ty = RT_MIXED;
		break;
	}

	return ty;
}

// oneM2M absolute timestamps carry no timezone offset and are UTC
// (TS-0004 clause 6.3.3, m2m:timestamp). This used to format with localtime()
// while every parser reads timestamps back with timegm(), so on a CSE not
// running in UTC each stored ct/lt/et came back offset by the local UTC offset:
// missing-data detection compared `now` against an `lt` hours in the future and
// so never fired, and a client-supplied et was compared against a local-time now.
// Seconds and nanoseconds now come from a single clock reading, so the
// millisecond part always belongs to the second it is appended to.
char* get_local_time(int diff)
{
	struct timespec specific_time;
	clock_gettime(CLOCK_REALTIME, &specific_time);
	time_t t = specific_time.tv_sec - diff;
	struct tm tm;
	gmtime_r(&t, &tm);

	char year[16], mon[16], day[16], hour[16], minute[16], sec[16], millsec[16];

	snprintf(year, sizeof(year), "%d", tm.tm_year + 1900);
	snprintf(mon, sizeof(mon), "%02d", tm.tm_mon + 1);
	snprintf(day, sizeof(day), "%02d", tm.tm_mday);
	snprintf(hour, sizeof(hour), "%02d", tm.tm_hour);
	snprintf(minute, sizeof(minute), "%02d", tm.tm_min);
	snprintf(sec, sizeof(sec), "%02d", tm.tm_sec);
	snprintf(millsec, sizeof(millsec), "%03d", (int)(specific_time.tv_nsec / 1000000));

	char* local_time = (char*)malloc(25 * sizeof(char));

	*local_time = '\0';
	strcat(local_time, year);
	strcat(local_time, mon);
	strcat(local_time, day);
	strcat(local_time, "T");
	strcat(local_time, hour);
	strcat(local_time, minute);
	strcat(local_time, sec);
	strcat(local_time, ",");
	strcat(local_time, millsec);

	return local_time;
}

char* get_resource_key(ResourceType ty)
{
	char* key = NULL;
	switch (ty)
	{
	case RT_CSE:
		key = "m2m:cb";
		break;
	case RT_AE:
		key = "m2m:ae";
		break;
	case RT_CNT:
		key = "m2m:cnt";
		break;
	case RT_CIN:
		key = "m2m:cin";
		break;
	case RT_SUB:
		key = "m2m:sub";
		break;
	case RT_GRP:
		key = "m2m:grp";
		break;
	case RT_ACP:
		key = "m2m:acp";
		break;
	case RT_CSR:
		key = "m2m:csr";
		break;
	case RT_ACPA:
		key = "m2m:acpA";
		break;
	case RT_AEA:
		key = "m2m:aeA";
		break;
	case RT_CNTA:
		key = "m2m:cntA";
		break;
	case RT_CINA:
		key = "m2m:cinA";
		break;
	case RT_TS:
		key = "m2m:ts";
		break;
	case RT_TSI:
		key = "m2m:tsi";
		break;
	case RT_CBA:
		key = "m2m:cbA";
		break;
	case RT_CSRA:
		key = "m2m:csrA";
		break;
	case RT_FCNTA:
		key = "m2m:fcntA";
		break;
	case RT_FCNT:
		key = "m2m:fcnt";
		break;
	case RT_FCIN:
		key = "m2m:fcin";
		break;
	case RT_GRPA:
		key = "m2m:grpA";
		break;
	case RT_TSA:
		key = "m2m:tsA";
		break;
	case RT_NOD:
		key = "m2m:nod";
		break;
	default:
		key = "general";
		break;
	}
	return key;
}

void set_o2pt_rsc(oneM2MPrimitive* o2pt, int rsc)
{
	o2pt->rsc = rsc;
}

int is_json_valid_char(char c)
{
	return (('!' <= c && c <= '~') || c == ' ');
}

ResourceType parse_object_type_cjson(cJSON* cjson)
{
	ResourceType ty;

	if (!cjson)
		return RT_MIXED;

	if (cJSON_GetObjectItem(cjson, "m2m:cb") || cJSON_GetObjectItem(cjson, "m2m:cse"))
		ty = RT_CSE;
	else if (cJSON_GetObjectItem(cjson, "m2m:ae"))
		ty = RT_AE;
	else if (cJSON_GetObjectItem(cjson, "m2m:cnt"))
		ty = RT_CNT;
	else if (cJSON_GetObjectItem(cjson, "m2m:cin"))
		ty = RT_CIN;
	else if (cJSON_GetObjectItem(cjson, "m2m:sub"))
		ty = RT_SUB;
	else if (cJSON_GetObjectItem(cjson, "m2m:ts"))
		ty = RT_TS;
	else if (cJSON_GetObjectItem(cjson, "m2m:tsi"))
		ty = RT_TSI;
	else if (cJSON_GetObjectItem(cjson, "m2m:grp"))
		ty = RT_GRP;
	else if (cJSON_GetObjectItem(cjson, "m2m:acp"))
		ty = RT_ACP;
	else if (cJSON_GetObjectItem(cjson, "m2m:csr"))
		ty = RT_CSR;
	else if (cJSON_GetObjectItem(cjson, "m2m:nod"))
		ty = RT_NOD;
	else if (cJSON_GetObjectItem(cjson, "m2m:cba"))
		ty = RT_CBA;
	else if (cJSON_GetObjectItem(cjson, "m2m:csra"))
		ty = RT_CSRA;
	else if (cJSON_GetObjectItem(cjson, "m2m:aea"))
		ty = RT_AEA;
	else if (cJSON_GetObjectItem(cjson, "m2m:cnta"))
		ty = RT_CNTA;
	else if (cJSON_GetObjectItem(cjson, "m2m:grpa"))
		ty = RT_GRPA;
	else if (cJSON_GetObjectItem(cjson, "m2m:tsa"))
		ty = RT_TSA;
	else if (cJSON_GetObjectItem(cjson, "m2m:cina"))
		ty = RT_CINA;
	else if (cJSON_GetObjectItem(cjson, "m2m:fcnt"))
		ty = RT_FCNT;
	else if (cJSON_GetObjectItem(cjson, "m2m:acpa"))
		ty = RT_ACPA;
	else
	{
		ty = RT_MIXED;
		cJSON *item = cjson->child;
		while (item)
		{
			if (item->type == cJSON_Object && item->string)
			{
				// Check if this is a FlexContainer by looking for SDT shortname format (contains ':')
				// For create requests, we also verify 'cnd' attribute exists
				// For update requests, 'cnd' might not be present
				if (strchr(item->string, ':'))
				{
					// "<specialization>Annc" is the announced variant
					size_t len = strlen(item->string);
					if (len > 4 && !strcmp(item->string + len - 4, "Annc"))
					{
						ty = RT_FCNTA;
						break;
					}
					cJSON *cnd = cJSON_GetObjectItem(item, "cnd");
					if (cnd && cnd->type == cJSON_String)
					{
						// Definitely a FlexContainer (create request)
						ty = RT_FCNT;
						break;
					}
					else
					{
						// Assume FlexContainer (update request without 'cnd')
						ty = RT_FCNT;
						break;
					}
				}
			}
			item = item->next;
		}
	}

	return ty;
}

char* resource_identifier(ResourceType ty, char* ct)
{
	char* ri = (char*)calloc(32, sizeof(char));

	switch (ty)
	{
	case RT_AE:
		strcpy(ri, "CAE");
		break;
	case RT_CNT:
		strcpy(ri, "3-");
		break;
	case RT_CIN:
		strcpy(ri, "4-");
		break;
	case RT_SUB:
		strcpy(ri, "23-");
		break;
	case RT_TS:
		strcpy(ri, "29-");
		break;
	case RT_TSI:
		strcpy(ri, "30-");
		break;
	case RT_ACP:
		strcpy(ri, "1-");
		break;
	case RT_GRP:
		strcpy(ri, "9-");
		break;
	case RT_NOD:
		strcpy(ri, "14-");
		break;
	case RT_CSR:
		strcpy(ri, "16-");
		break;
	case RT_ACPA:
		strcpy(ri, "10001-");
		break;
	case RT_CBA:
		strcpy(ri, "10005-");
		break;
	case RT_CSRA:
		strcpy(ri, "10016-");
		break;
	case RT_AEA:
		strcpy(ri, "10002-");
		break;
	case RT_CNTA:
		strcpy(ri, "10003-");
		break;
	case RT_GRPA:
		strcpy(ri, "10009-");
		break;
	case RT_TSA:
		strcpy(ri, "10029-");
		break;
	case RT_CINA:
		strcpy(ri, "10004-");
		break;
	case RT_FCNTA:
		strcpy(ri, "10028-");
		break;
	case RT_FCNT:
		strcpy(ri, "28-");
		break;
	case RT_FCIN:
		strcpy(ri, "58-");
		break;
	}

	// struct timespec specific_time;
	// int millsec;
	static int n = 0;

	char buf[32] = "\0";

	// clock_gettime(CLOCK_REALTIME, &specific_time);
	// millsec = floor(specific_time.tv_nsec/1.0e6);

	sprintf(buf, "%s%04d", ct, n);
	n = (n + 1) % 10000;

	strcat(ri, buf);

	return ri;
}

int delete_oldest_fcin_rtnode(RTNode *fcnt_rtnode)
{
	if (!fcnt_rtnode) return -1;

	RTNode *oldest = NULL;
	int min_st = INT_MAX;

	// Walk children to find oldest FCIN by lowest st (stateTag)
	RTNode *child = fcnt_rtnode->child;
	while (child)
	{
		if (child->ty == RT_FCIN)
		{
			cJSON *st_obj = cJSON_GetObjectItem(child->obj, "st");
			if (st_obj && cJSON_IsNumber(st_obj))
			{
				if (st_obj->valueint < min_st)
				{
					min_st = st_obj->valueint;
					oldest = child;
				}
			}
			else if (!oldest)
			{
				// FCIN without st - treat as oldest candidate
				oldest = child;
			}
		}
		child = child->sibling_right;
	}

	if (!oldest)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "No FCIN child found to delete");
		return -1;
	}

	// Get cs before deletion
	cJSON *cs_obj = cJSON_GetObjectItem(oldest->obj, "cs");
	int deleted_cs = (cs_obj && cJSON_IsNumber(cs_obj)) ? cs_obj->valueint : 0;

	logger("UTIL", LOG_LEVEL_DEBUG, "Deleting oldest FCIN (st=%d, cs=%d) - no notification", min_st, deleted_cs);

	// Delete from DB (no notification - per standard requirement)
	db_delete_onem2m_resource(oldest);

	// Free RTNode (properly unlinks from sibling chain)
	free_rtnode(oldest);

	return deleted_cs;
}


void delete_cin_under_cnt_mni_mbs(RTNode *rtnode)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "call delete_cin_under_cnt_mni_mbs");
	cJSON* cnt = rtnode->obj;
	cJSON* cni_obj = NULL;
	cJSON* cbs_obj = NULL;
	cJSON* mni_obj = NULL;
	cJSON* mbs_obj = NULL;
	int cni, mni, cbs, mbs, tmp = 0;

	if ((cni_obj = cJSON_GetObjectItem(cnt, "cni")))
	{
		cni = cni_obj->valueint;
	}
	if ((mni_obj = cJSON_GetObjectItem(cnt, "mni")))
	{
		mni = mni_obj->valueint;
	}
	else
	{
		mni = DEFAULT_MAX_NR_INSTANCES;
	}
	if ((cbs_obj = cJSON_GetObjectItem(cnt, "cbs")))
	{
		cbs = cbs_obj->valueint;
	}
	if ((mbs_obj = cJSON_GetObjectItem(cnt, "mbs")))
	{
		mbs = mbs_obj->valueint;
	}
	else
	{
		mbs = DEFAULT_MAX_BYTE_SIZE;
	}
	if (cni <= mni && cbs <= mbs)
		return;

	if (cni == mni + 1)
	{
		tmp = db_delete_one_cin_mni(rtnode);
		if (tmp == -1)
		{
			logger("UTIL", LOG_LEVEL_ERROR, "delete_cin_under_cnt_mni_mbs error");
		}
		cbs -= tmp;
		cni--;
	}

	if (cni > mni || cbs > mbs)
	{
		RTNode* head = db_get_cin_rtnode_list(rtnode);
		RTNode* right;

		while ((mni >= 0 && cni > mni) || (mbs >= 0 && cbs > mbs))
		{
			if (head)
			{
				right = head->sibling_right;
				db_delete_onem2m_resource(head);
				cbs -= cJSON_GetObjectItem(head->obj, "cs")->valueint;
				cni--;
				free_rtnode(head);
				head = right;
			}
			else
			{
				break;
			}
		}
		if (head)
			free_rtnode_list(head);
	}

	if (cni_obj->valueint != cni)
	{
		cJSON_SetIntValue(cni_obj, cni);
	}
	if (cbs_obj->valueint != cbs)
	{
		cJSON_SetIntValue(cbs_obj, cbs);
	}

	cJSON* st = cJSON_GetObjectItem(rtnode->obj, "st");
	cJSON_SetIntValue(st, st->valueint + 1);
	db_update_resource(rtnode->obj, get_ri_rtnode(rtnode), RT_CNT);

}

/**
 * @brief build rcn RCN_CHILD_RESOURCES
 * @param o2pt oneM2MPrimitive
 * @param rtnode target resource tree node
 * @param result_obj cJSON object
 * @remark Internally call rcn4 with offset 1
 */
void build_rcn8(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int ofst, int lim, int level)
{
	RTNode* child = rtnode->child;
	cJSON* target = cJSON_GetObjectItem(result_obj, get_resource_key(rtnode->ty));
	if (!target)
		target = cJSON_AddObjectToObject(result_obj, get_resource_key(rtnode->ty));
	while (child)
	{
		if (child->ty != RT_CIN && child->ty != RT_FCIN)
		{
			build_child_structure(o2pt, child, target, &ofst, &lim, level - 1, RCN_CHILD_RESOURCES);
		}
		child = child->sibling_right;
	}
	if (rtnode->ty == RT_CNT)
	{
		cJSON* pjson;
		RTNode* cin_list_head = db_get_cin_rtnode_list(rtnode);

		RTNode* cin = cin_list_head;

		while (cin)
		{
			if (ofst <= 0 && lim > 0)
			{
				if (isResourceAptFC(o2pt, cin, o2pt->fc))
				{
					if (ofst > 0)
					{
						ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_CIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(cin->ty), pjson);
						}
						lim -= 1;
					}
				}
			}
			cin = cin->sibling_right;
		}
		free_rtnode_list(cin_list_head);
	}
	if (rtnode->ty == RT_FCNT)
	{
		cJSON *pjson;
		RTNode *fcin_list_head = db_get_fcin_rtnode_list(rtnode);

		RTNode *fcin = fcin_list_head;

		while (fcin)
		{
			if (ofst <= 0 && lim > 0)
			{
				if (isResourceAptFC(o2pt, fcin, o2pt->fc))
				{
					if (ofst > 0)
					{
						ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_FCIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(fcin->ty), pjson);
						}
						lim -= 1;
					}
				}
			}
			fcin = fcin->sibling_right;
		}
		free_rtnode_list(fcin_list_head);
	}
	logger("UTIL", LOG_LEVEL_DEBUG, "ofst : %d, lim : %d", ofst, lim);
	if (lim < 0)
	{
		o2pt->cnst = CS_PARTIAL_CONTENT;
	}
}

void build_rcn6(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int ofst, int lim, int level)
{
	cJSON* root = cJSON_AddObjectToObject(result_obj, "m2m:rrl");
	cJSON* target = cJSON_AddArrayToObject(root, "rrf");
	get_child_references(o2pt, rtnode, target, &ofst, &lim, level, RCN_CHILD_RESOURCE_REFERENCES);
}

/**
 * @brief build rcn RCN_ATTRIBTUES_AND_CHILD_RESOURCE_REFERENCE
 * @param o2pt oneM2MPrimitive
 * @param rtnode target resource tree node
 * @param result_obj cJSON object
 * @param offset offset
 * @param limit limit
 * @remark build json with rcn 5
 */
void build_rcn5(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int ofst, int lim, int level)
{
	cJSON *dup = cJSON_Duplicate(rtnode->obj, true);
	if (rtnode->ty == RT_FCNT) sanitize_fcnt_response(dup);
	cJSON_AddItemToObject(result_obj, get_resource_key(rtnode->ty), dup);
	cJSON *target = cJSON_GetObjectItem(result_obj, get_resource_key(rtnode->ty));
	target = cJSON_AddArrayToObject(target, "ch");
	get_child_references(o2pt, rtnode, target, &ofst, &lim, level - 1, RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES);
}

/**
 * @brief build rcn RCN_ATTRIBUTE_AND_CHILD_RESOURCES
 * @param o2pt oneM2MPrimitive
 * @param rtnode target resource tree node
 * @param result_obj cJSON object
 * @param offset offset
 * @param limit limit
 * @remark build json with rcn 4
 */
void build_rcn4(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int ofst, int lim, int level)
{
	cJSON *dup = cJSON_Duplicate(rtnode->obj, true);
	if (rtnode->ty == RT_FCNT) sanitize_fcnt_response(dup);
	cJSON_AddItemReferenceToObject(result_obj, get_resource_key(rtnode->ty), dup);
	RTNode *child = rtnode->child;
	cJSON *target = cJSON_GetObjectItem(result_obj, get_resource_key(rtnode->ty));
	if (!target)
		target = cJSON_AddObjectToObject(result_obj, get_resource_key(rtnode->ty));
	while (child)
	{
		if (child->ty != RT_CIN && child->ty != RT_FCIN)
		{
			build_child_structure(o2pt, child, target, &ofst, &lim, level - 1, RCN_ATTRIBUTES_AND_CHILD_RESOURCES);
		}
		child = child->sibling_right;
	}
	if (rtnode->ty == RT_CNT)
	{
		cJSON* pjson;
		RTNode* cin_list_head = db_get_cin_rtnode_list(rtnode);

		RTNode* cin = cin_list_head;

		while (cin)
		{
			if (ofst <= 0 && lim > 0)
			{
				if (isResourceAptFC(o2pt, cin, o2pt->fc))
				{
					if (ofst > 0)
					{
						ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_CIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(cin->ty), pjson);
						}
						lim -= 1;
					}
				}
			}
			cin = cin->sibling_right;
		}
		free_rtnode_list(cin_list_head);
	}
	if (rtnode->ty == RT_FCNT)
	{
		cJSON *pjson;
		RTNode *fcin_list_head = db_get_fcin_rtnode_list(rtnode);

		RTNode *fcin = fcin_list_head;

		while (fcin)
		{
			if (ofst <= 0 && lim > 0)
			{
				if (isResourceAptFC(o2pt, fcin, o2pt->fc))
				{
					if (ofst > 0)
					{
						ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_FCIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(fcin->ty), pjson);
						}
						lim -= 1;
					}
				}
			}
			fcin = fcin->sibling_right;
		}
		free_rtnode_list(fcin_list_head);
	}
	logger("UTIL", LOG_LEVEL_DEBUG, "ofst : %d, lim : %d", ofst, lim);
	if (lim < 0)
	{
		o2pt->cnst = CS_PARTIAL_CONTENT;
	}
}

/**
 * @brief get child references
 * @param o2pt oneM2MPrimitive
 * @param rtnode target resource tree node
 * @param result_obj cJSON Array to store child references
 * @param offset offset
 * @param limit limit
 * @param level level
 */
void get_child_references(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int* ofst, int* lim, int level, int rcn)
{
	RTNode* child = rtnode->child;
	cJSON* root = NULL;
	bool apt;
	logger("UTIL", LOG_LEVEL_DEBUG, "get_child_references %s", rtnode->uri);
	while (child)
	{
		apt = false;
		if (child->ty != RT_CIN && child->ty != RT_FCIN)
		{
			if (*ofst <= 0 && *lim > 0)
			{
				if (isResourceAptFC(o2pt, child, o2pt->fc))
				{
					apt = true;
					root = cJSON_CreateObject();
					cJSON_AddStringToObject(root, "nm", child->rn);
					cJSON_AddNumberToObject(root, "typ", child->ty);
					if (o2pt->drt == DRT_STRUCTURED)
					{
						cJSON_AddStringToObject(root, "val", child->uri);
					}
					else
					{
						cJSON_AddStringToObject(root, "val", cJSON_GetObjectItem(child->obj, "ri")->valuestring);
					}
					cJSON_AddItemToArray(result_obj, root);
				}
				else
				{
					*ofst -= 1;
				}
			}
		}
		if (child->ty == RT_FCNT)
		{
			RTNode *fcin_list_head = db_get_fcin_rtnode_list(child);

			RTNode *fcin = fcin_list_head;

			while (fcin)
			{
				if (*ofst <= 0 && *lim > 0)
				{
					if (isResourceAptFC(o2pt, fcin, o2pt->fc))
					{
						root = cJSON_CreateObject();
						cJSON_AddStringToObject(root, "nm", fcin->rn);
						cJSON_AddNumberToObject(root, "typ", fcin->ty);
						if (o2pt->drt == DRT_STRUCTURED)
						{
							cJSON_AddStringToObject(root, "val", child->uri);
						}
						else
						{
							cJSON_AddStringToObject(root, "val", cJSON_GetObjectItem(child->obj, "ri")->valuestring);
						}
						cJSON_AddItemToArray(result_obj, root);
					}
					else
					{
						*ofst -= 1;
					}
				}
				fcin = fcin->sibling_right;
			}
			free_rtnode_list(fcin_list_head);
		}
		if (rcn == RCN_CHILD_RESOURCES || rcn == RCN_CHILD_RESOURCE_REFERENCES)
		{
			get_child_references(o2pt, child, result_obj, ofst, lim, level - 1, rcn);
		}
		else if (rcn == RCN_ATTRIBUTES_AND_CHILD_RESOURCES || rcn == RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES)
		{
			if (apt)
			{
				get_child_references(o2pt, child, result_obj, ofst, lim, level - 1, rcn);
			}
		}
		child = child->sibling_right;
	}
	if (rtnode->ty == RT_CNT)
	{
		RTNode* cin_list_head = db_get_cin_rtnode_list(rtnode);

		RTNode* cin = cin_list_head;

		while (cin)
		{
			if (*ofst <= 0 && *lim > 0)
			{
				if (isResourceAptFC(o2pt, cin, o2pt->fc))
				{
					root = cJSON_CreateObject();
					cJSON_AddStringToObject(root, "nm", cin->rn);
					cJSON_AddNumberToObject(root, "typ", cin->ty);
					if (o2pt->drt == DRT_STRUCTURED)
					{
						cJSON_AddStringToObject(root, "val", cin->uri);
					}
					else
					{
						cJSON_AddStringToObject(root, "val", cJSON_GetObjectItem(cin->obj, "ri")->valuestring);
					}
					cJSON_AddItemToArray(result_obj, root);
				}
				else
				{
					*ofst -= 1;
				}
			}
			cin = cin->sibling_right;
		}
		free_rtnode_list(cin_list_head);
	}
	if (rtnode->ty == RT_FCNT)
	{
		RTNode *fcin_list_head = db_get_fcin_rtnode_list(rtnode);

		RTNode *fcin = fcin_list_head;

		while (fcin)
		{
			if (*ofst <= 0 && *lim > 0)
			{
				if (isResourceAptFC(o2pt, fcin, o2pt->fc))
				{
					root = cJSON_CreateObject();
					cJSON_AddStringToObject(root, "nm", fcin->rn);
					cJSON_AddNumberToObject(root, "typ", fcin->ty);
					if (o2pt->drt == DRT_STRUCTURED)
					{
						cJSON_AddStringToObject(root, "val", rtnode->uri);
					}
					else
					{
						cJSON_AddStringToObject(root, "val", cJSON_GetObjectItem(rtnode->obj, "ri")->valuestring);
					}
					cJSON_AddItemToArray(result_obj, root);
				}
				else
				{
					*ofst -= 1;
				}
			}
			fcin = fcin->sibling_right;
		}
		free_rtnode_list(fcin_list_head);
	}
}

void build_child_structure(oneM2MPrimitive* o2pt, RTNode* rtnode, cJSON* result_obj, int* ofst, int* lim, int level, int rcn)
{
	// logger("UTIL", LOG_LEVEL_DEBUG, "build_child_structure %s", rtnode->uri);
	cJSON* pjson = NULL, * target = NULL;
	if (level <= 0)
		return;
	if (*lim <= 0)
	{
		*lim = -1;
		return;
	}
	if (*lim > 0)
	{
		if (isResourceAptFC(o2pt, rtnode, o2pt->fc))
		{
			if (*ofst > 0)
			{
				*ofst -= 1;
			}
			else
			{
				target = cJSON_Duplicate(rtnode->obj, true);
				if (rtnode->ty == RT_FCNT) sanitize_fcnt_response(target);
				if (pjson = cJSON_GetObjectItem(result_obj, get_resource_key(rtnode->ty)))
				{
					cJSON_AddItemToArray(pjson, target);
				}
				else
				{
					pjson = cJSON_CreateArray();
					cJSON_AddItemToArray(pjson, target);
					cJSON_AddItemToObject(result_obj, get_resource_key(rtnode->ty), pjson);
				}
				*lim -= 1;
			}
		}
	}
	if (*lim > 0 && level > 0 && rtnode->ty == RT_CNT)
	{
		RTNode* cin_list_head = db_get_cin_rtnode_list(rtnode);

		RTNode* cin = cin_list_head;

		while (cin)
		{
			if (*ofst <= 0 && *lim > 0)
			{
				if (isResourceAptFC(o2pt, cin, o2pt->fc))
				{
					if (*ofst > 0)
					{
						*ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_CIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(cin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(cin->ty), pjson);
						}
						*lim -= 1;
					}
				}
			}
			cin = cin->sibling_right;
		}
		free_rtnode_list(cin_list_head);
	}
	if (*lim > 0 && level > 0 && rtnode->ty == RT_FCNT)
	{
		RTNode *fcin_list_head = db_get_fcin_rtnode_list(rtnode);

		RTNode *fcin = fcin_list_head;

		while (fcin)
		{
			if (*ofst <= 0 && *lim > 0)
			{
				if (isResourceAptFC(o2pt, fcin, o2pt->fc))
				{
					if (*ofst > 0)
					{
						*ofst -= 1;
					}
					else
					{
						if (pjson = cJSON_GetObjectItem(target ? target : result_obj, get_resource_key(RT_FCIN)))
						{
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
						}
						else
						{
							pjson = cJSON_CreateArray();
							cJSON_AddItemToArray(pjson, cJSON_Duplicate(fcin->obj, true));
							cJSON_AddItemToObject(target ? target : result_obj, get_resource_key(fcin->ty), pjson);
						}
						*lim -= 1;
					}
				}
			}
			fcin = fcin->sibling_right;
		}
		free_rtnode_list(fcin_list_head);
	}

	RTNode* child = rtnode->child;
	while (child)
	{
		if (child->ty == RT_CIN || child->ty == RT_FCIN)
		{
			child = child->sibling_right;
			continue;
		}

		if (target)
		{
			build_child_structure(o2pt, child, target, ofst, lim, level - 1, rcn);
		}
		else
		{
			if (rcn == RCN_CHILD_RESOURCES || rcn == RCN_CHILD_RESOURCE_REFERENCES)
				build_child_structure(o2pt, child, result_obj, ofst, lim, level - 1, rcn);
		}
		child = child->sibling_right;
	}
}

RTNode* latest_cin_list(RTNode* cinList, int num)
{
	RTNode* head, * tail;
	head = tail = cinList;
	int cnt = 1;

	while (tail->sibling_right)
	{
		tail = tail->sibling_right;
		cnt++;
	}

	for (int i = 0; i < cnt - num; i++)
	{
		head = head->sibling_right;
		free_rtnode(head->sibling_left);
		head->sibling_left = NULL;
	}

	return head;
}


bool init_server()
{
	bool setup = false;
	char poa[128] = { 0 };

	rt = (ResourceTree*)calloc(1, sizeof(ResourceTree));

	cJSON* cse, * acp;

	cse = db_get_resource(CSE_BASE_RI, RT_CSE);

	if (!cse)
	{
		setup = true;
		cse = cJSON_CreateObject();
		init_cse(cse);
		db_store_resource(cse, CSE_BASE_NAME);
	}
	else
	{
		const char *derived[] = { "srt", "srv", NULL };
		cJSON *fresh = cJSON_CreateObject();
		cJSON *changed = cJSON_CreateObject();
		cJSON *now = NULL;
		char *lt = NULL;

		init_cse(fresh);
		for (int i = 0; derived[i]; i++)
		{
			now = cJSON_GetObjectItem(fresh, derived[i]);
			if (cJSON_Compare(now, cJSON_GetObjectItem(cse, derived[i]), true))
				continue;
			cJSON_DeleteItemFromObject(cse, derived[i]);
			cJSON_AddItemToObject(cse, derived[i], cJSON_Duplicate(now, true));
			cJSON_AddItemToObject(changed, derived[i], cJSON_Duplicate(now, true));
		}
		if (changed->child)
		{
			lt = get_local_time(0);
			cJSON_DeleteItemFromObject(cse, "lt");
			cJSON_AddStringToObject(cse, "lt", lt);
			cJSON_AddStringToObject(changed, "lt", lt);
			free(lt);
			if (db_update_resource(changed, CSE_BASE_RI, RT_CSE) != 1)
				logger("UTIL", LOG_LEVEL_ERROR, "Failed to store refreshed CSEBase attributes");
		}
		cJSON_Delete(fresh);
		cJSON_Delete(changed);

		cJSON* rr = cJSON_GetObjectItem(cse, "rr");
		if (rr->valueint == 1)
			rr->type = cJSON_True;
		else
			rr->type = cJSON_False;
		// cJSON_SetBoolValue(cJSON_GetObjectItem(cse, "rr"), false);
	}
	cJSON* poa_obj = cJSON_CreateArray();

#ifdef NIC_NAME
	struct ifreq ifr;
	char ipstr[40];
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	strncpy(ifr.ifr_name, NIC_NAME, IFNAMSIZ);

	if (ioctl(s, SIOCGIFADDR, &ifr) < 0)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "NIC_NAME is invalid, using SERVER_IP");
		sprintf(ipstr, "%s", SERVER_IP);
	}
	else
	{
		inet_ntop(AF_INET, ifr.ifr_addr.sa_data + 2, ipstr, sizeof(struct sockaddr));
		logger("UTIL", LOG_LEVEL_INFO, "NIC IP : %s", ipstr);
	}
	close(s);
	sprintf(poa, "http://%s:%s", ipstr, SERVER_PORT);
	cJSON_AddItemToArray(poa_obj, cJSON_CreateString(poa));
#endif
	sprintf(poa, "http://%s:%s", SERVER_IP, SERVER_PORT);
	cJSON_AddItemToArray(poa_obj, cJSON_CreateString(poa));

#ifdef ENABLE_MQTT
	sprintf(poa, "mqtt://%s:%d", SERVER_IP, MQTT_PORT);
	cJSON_AddItemToArray(poa_obj, cJSON_CreateString(poa));
#endif

#ifdef ENABLE_COAP
#ifdef ENABLE_COAP_DTLS
	sprintf(poa, "coaps://%s:%d", SERVER_IP, COAP_PORT);
#else
	sprintf(poa, "coap://%s:%d", SERVER_IP, COAP_PORT);
#endif
	cJSON_AddItemToArray(poa_obj, cJSON_CreateString(poa));
#endif

	cJSON_AddItemToObject(cse, "poa", poa_obj);

	rt->cb = create_rtnode(cse, RT_CSE);
	return setup;
}

bool bootstrap_cse()
{
	bool initialBoot = init_server();

	init_resource_tree();

	if (initialBoot)
	{
		cJSON *acp = cJSON_CreateObject();
		init_acp(acp);
		db_store_resource(acp, CSE_BASE_NAME "/defaultACP");
		RTNode *acp_rtnode = create_rtnode(acp, RT_ACP);
		add_child_resource_tree(rt->cb, acp_rtnode);
	}

	if (SERVER_TYPE == MN_CSE || SERVER_TYPE == ASN_CSE)
	{
		if (register_remote_cse() != 0)
		{
			logger("UTIL", LOG_LEVEL_ERROR, "Remote CSE registration failed");
			return false;
		}
		if (create_local_csr())
		{
			logger("UTIL", LOG_LEVEL_ERROR, "Local CSR creation failed");
			return false;
		}
	}

	return true;
}

#ifdef UPPERTESTER
int reset_cse()
{
	logger("UTIL", LOG_LEVEL_INFO, "reset_cse: bringing CSE back to factory state");

#if MONO_THREAD == 0
	pthread_mutex_lock(&main_lock);
#endif

	// 0) Forget missing-data detection state; the resources it refers to are
	//    about to be freed.
	ts_md_clear_all();

	// 1) Drop the in-memory resource tree (mirrors stop_server teardown).
	if (rt)
	{
		free_all_nodelist(rt->csr_list);
		if (rt->cb)
			free_rtnode(rt->cb);   // recursively frees CSEBase and all descendants
		free(rt);
		rt = NULL;
	}

	// 2) Wipe every stored resource.
	if (!db_reset_all())
	{
#if MONO_THREAD == 0
		pthread_mutex_unlock(&main_lock);
#endif
		logger("UTIL", LOG_LEVEL_ERROR, "reset_cse: db_reset_all failed");
		return -1;
	}

	// 3) Rebuild from scratch (init_server sees an empty DB -> initialBoot path).
	bool ok = bootstrap_cse();

#if MONO_THREAD == 0
	pthread_mutex_unlock(&main_lock);
#endif

	if (!ok)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "reset_cse: bootstrap_cse failed");
		return -1;
	}
	logger("UTIL", LOG_LEVEL_INFO, "reset_cse: done");
	return 0;
}
#endif

int result_parse_uri(oneM2MPrimitive* o2pt, RTNode* rtnode)
{
	if (!rtnode)
	{
		handle_error(o2pt, RSC_NOT_FOUND, "URI is invalid");
		return -1;
	}
	else
	{
		return 0;
	}
}

int check_mandatory_attributes(oneM2MPrimitive* o2pt)
{
	if (o2pt->rvi == RVI_NONE)
	{
		handle_error(o2pt, RSC_BAD_REQUEST, "rvi is mandatory");
		return -1;
	}
	if ((!o2pt->fr || strlen(o2pt->fr) == 0) && !(o2pt->op == OP_CREATE && o2pt->ty == RT_AE))
	{
		handle_error(o2pt, RSC_BAD_REQUEST, "originator is mandatory");
		return -1;
	}
	return 0;
}

/**
 * @brief check privilege of originator
 * @param o2pt oneM2MPrimitive
 * @param rtnode resource node
 * @param acop access control operation
 * @return 0 if success, -1 if fail
 */
static char* get_normalized_originator(oneM2MPrimitive* o2pt)
{
	if (!o2pt || !o2pt->fr)
	{
		return NULL;
	}

	if (isSPIDLocal(o2pt->fr))
	{
		RTNode* origin_rtnode = find_rtnode(o2pt->fr);
		char* origin_ri = origin_rtnode ? get_ri_rtnode(origin_rtnode) : NULL;
		if (origin_ri)
		{
			return origin_ri;
		}
	}

	return o2pt->fr;
}

static int deny_privilege(oneM2MPrimitive* o2pt)
{
	handle_error(o2pt, RSC_ORIGINATOR_HAS_NO_PRIVILEGE, "originator has no privilege");
	return -1;
}

int check_privilege(oneM2MPrimitive* o2pt, RTNode* rtnode, ACOP acop)
{
	if (!o2pt || !rtnode || !rtnode->obj)
	{
		return o2pt ? deny_privilege(o2pt) : -1;
	}

	logger("UTIL", LOG_LEVEL_DEBUG, "check_privilege : %s : %d", o2pt->fr ? o2pt->fr : "(null)", acop);

	ACOP effective_acop = acop;
	if (o2pt->op == OP_CREATE && o2pt->ty == RT_SUB)
	{
		effective_acop |= ACOP_RETRIEVE;
	}

	RTNode* target_rtnode = rtnode;
#ifdef ADMIN_AE_ID
	if (o2pt->fr && !strcmp(o2pt->fr, ADMIN_AE_ID))
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "ADMIN_AE_ID : %s", o2pt->fr);
		return 0;
	}
#endif

	/* Anonymous AE registration is the only operation accepted without an Originator. */
	if (!o2pt->fr || strlen(o2pt->fr) == 0 || !strcmp(o2pt->fr, "C"))
	{
		if (o2pt->op == OP_CREATE && o2pt->ty == RT_AE)
		{
			return 0;
		}
		return deny_privilege(o2pt);
	}

	char* origin = get_normalized_originator(o2pt);
	if (!origin)
	{
		return deny_privilege(o2pt);
	}

	/*
	 * TS-0001 9.6.2: access to an ACP itself is governed exclusively by
	 * that ACP's selfPrivileges.  Do not fall through to its parent policy.
	 */
	if (target_rtnode->ty == RT_ACP)
	{
		int pvs_acop = get_acop_origin(o2pt, origin, target_rtnode, 1);
		if ((pvs_acop & effective_acop) == effective_acop)
		{
			return 0;
		}
		return deny_privilege(o2pt);
	}

	/* CSR self-access is defined by the registration relationship. */
	if (acop != ACOP_CREATE && rtnode->ty == RT_CSR)
	{
		if (origin && !strcmp(origin, cJSON_GetObjectItem(target_rtnode->obj, "csi")->valuestring))
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "originator is the owner");
			return 0;
		}
	}

	// Annc shortcut hosting -> remote
	if (acop != ACOP_CREATE && rtnode->ty > 10000 && rtnode->ty < 20000) {
		char *lnk = cJSON_GetObjectItem(rtnode->obj, "lnk")->valuestring;
		if (checkResourceCseID(lnk, o2pt->fr)) {
			if (acop == ACOP_UPDATE || acop == ACOP_DELETE) {
				logger("UTIL", LOG_LEVEL_DEBUG, "originator is the cse of the owner of the resource");
				return 0;
			}

		} else {
			if (acop == ACOP_DELETE) {
				logger("UTIL", LOG_LEVEL_DEBUG, "originator is not the cse of the owner of the resource");
				return deny_privilege(o2pt);
			}
		}
	}

	// Annc shortcut remote -> hosting
	// remote cse already checked privielege of originator to access the <Annc> resource,
	// and the <Annc> resource has same privilege as the original resource,
	// so hosting cse can believe the remote cse's request and allow the remote cse to access the originar resource
	// announcementSyncType (ast) exists from R4: only then may the remote CSE update through the annc
#if CSE_RVI >= RVI_4
	if (o2pt->rvi >= RVI_4)
	{
		cJSON *ast = cJSON_GetObjectItem(rtnode->obj, "ast");
		if (ast) {
			int ast_val = cJSON_GetNumberValue(ast);
			if (acop == ACOP_UPDATE && ast_val == AST_BI_DIRECTIONAL) {
				cJSON *at = cJSON_GetObjectItem(rtnode->obj, "at");
				cJSON *target = NULL;
				cJSON_ArrayForEach(target, at) {
					if (checkResourceCseID(target->valuestring, o2pt->fr)) {
						logger("UTIL", LOG_LEVEL_DEBUG, "originator is the cse of announced resource");
						return 0;
					}
				}
			}
		} 
	}
#endif

	/*
	 * Resolve the effective policy before applying owner/creator defaults.
	 * An AE without acpi is the default-policy boundary: its creator has
	 * unrestricted access and other Originators are denied.  A child resource
	 * may inherit an explicit ACP from that AE, but ownership must not bypass it.
	 */
	RTNode* policy_rtnode = target_rtnode;
	while (policy_rtnode && !cJSON_GetObjectItem(policy_rtnode->obj, "acpi"))
	{
		if (policy_rtnode->ty == RT_AE)
		{
			char* ae_ri = get_ri_rtnode(policy_rtnode);
			if (ae_ri && !strcmp(origin, ae_ri))
			{
				logger("UTIL", LOG_LEVEL_DEBUG, "originator is the owner under the default access policy");
				return 0;
			}
			return deny_privilege(o2pt);
		}
		policy_rtnode = policy_rtnode->parent;
	}

	if (policy_rtnode && cJSON_GetObjectItem(policy_rtnode->obj, "acpi"))
	{
		if ((get_acop(o2pt, origin, policy_rtnode) & effective_acop) == effective_acop)
		{
			return 0;
		}
		return deny_privilege(o2pt);
	}

	/* No explicit or inherited ACP: apply the creator-only default policy. */
	cJSON* cr = cJSON_GetObjectItem(target_rtnode->obj, "cr");
	if (cr && cJSON_IsString(cr) && !strcmp(origin, cr->valuestring))
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "originator is the creator under the default access policy");
		return 0;
	}

	return deny_privilege(o2pt);
}

/**
 * @brief Resolve an acpi entry to the resource it references. An ACP hosted on
 *        another CSE is RETRIEVEd from there with this CSE's CSE-ID as the
 *        originator (reading an ACP is governed by its pvs, which the actual
 *        requester usually does not hold).
 * @param is_remote out: true if the node was fetched remotely; the caller must
 *        free_rtnode() it after use
 * @return resource node (caller checks ty), or NULL if not found / unreachable
 */
RTNode* resolve_acpi(char* acpi, bool* is_remote)
{
	*is_remote = false;
	if (!acpi)
		return NULL;

	char* addr = acpi;
	if (checkResourceAddressingType(acpi) == ABSOLUTE && isSPIDLocal(acpi))
	{
		// within our SP: "//<SP-ID>/<CSE-ID>/..." -> "/<CSE-ID>/..."
		if (!(addr = strchr(acpi + 2, '/')))
			return NULL;
	}
	// another SP's absolute address stays as is and is routed like any remote one

	if (addr[0] != '/')
		return find_rtnode(addr);

	if (isSpRelativeLocal(addr))
	{
		// "/<our CSE-ID>/<rest>": find_rtnode() only takes CSE-relative addresses
		char* rest = strchr(addr + 1, '/');
		return rest ? find_rtnode(rest + 1) : NULL;
	}

	int rsc = 0;
	RTNode* acp = get_remote_resource(addr, "/" CSE_BASE_RI, &rsc);
	if (!acp)
		logger("UTIL", LOG_LEVEL_DEBUG, "remote acp %s not retrieved (rsc %d)", addr, rsc);
	*is_remote = (acp != NULL);
	return acp;
}

static int get_acop_from_acpi_list(oneM2MPrimitive* o2pt, char* origin, cJSON* acpi_list)
{
	int acop = 0;
	cJSON* acpi = NULL;

	if (!origin || !acpi_list || !cJSON_IsArray(acpi_list))
	{
		return 0;
	}

	cJSON_ArrayForEach(acpi, acpi_list)
	{
		if (!cJSON_IsString(acpi))
		{
			continue;
		}

		bool is_remote = false;
		RTNode* acp = resolve_acpi(acpi->valuestring, &is_remote);
		if (acp && acp->ty == RT_ACP)
		{
			acop = (acop | get_acop_origin(o2pt, origin, acp, 0));
		}
		if (is_remote)
			free_rtnode(acp);
	}

	return acop;
}

int check_macp_privilege(oneM2MPrimitive* o2pt, RTNode* rtnode, ACOP acop)
{
	char* origin = o2pt ? o2pt->fr : NULL;
	if (!o2pt)
	{
		return -1;
	}
	if (!rtnode || !rtnode->obj || !origin)
	{
		return handle_error(o2pt, RSC_ORIGINATOR_HAS_NO_PRIVILEGE, "originator has no privilege");
	}

#ifdef ADMIN_AE_ID
	if (!strcmp(origin, ADMIN_AE_ID))
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "fopt privilege allowed by admin");
		return 0;
	}
#endif

	cJSON* macp = cJSON_GetObjectItem(rtnode->obj, "macp");
	if (macp && cJSON_IsArray(macp) && cJSON_GetArraySize(macp) > 0)
	{
		int macp_acop = get_acop_from_acpi_list(o2pt, origin, macp);
		if ((macp_acop & acop) == acop)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "fopt privilege allowed by macp");
			return 0;
		}

		logger("UTIL", LOG_LEVEL_DEBUG, "fopt privilege denied by macp");
		return handle_error(o2pt, RSC_ORIGINATOR_HAS_NO_PRIVILEGE, "originator has no privilege");
	}

	// TS-0001 fanOutPoint: if membersAccessControlPolicyIDs is absent,
	// use the access control policy defined for the parent group resource.
	logger("UTIL", LOG_LEVEL_DEBUG, "fopt privilege fallback to group acpi/default policy");
	return check_privilege(o2pt, rtnode, acop);
}

int get_acop(oneM2MPrimitive* o2pt, char* corigin, RTNode* rtnode)
{
	int acop = 0;

#ifdef ADMIN_AE_ID
	if (!strcmp(corigin, ADMIN_AE_ID))
	{
		return ALL_ACOP;
	}
#endif

	if (rtnode->ty == RT_ACP)
	{
		acop = (acop | get_acop_origin(o2pt, corigin, rtnode, 1));
		return acop;
	}

	/*
	 * TS-0001 (R3+): the default access policy applies only when acpi is not
	 * set, and that case is handled by check_privilege(). An acpi whose ACPs are
	 * all invalid or unreachable grants nothing.
	 */
	cJSON* acpiArr = get_acpi_rtnode(rtnode);
	if (!acpiArr)
		return 0;
	logger("UTIL", LOG_LEVEL_DEBUG, "get_acop : %s", rtnode->uri);

	cJSON* acpi = NULL;
	cJSON_ArrayForEach(acpi, acpiArr)
	{
		if (!cJSON_IsString(acpi) || !acpi->valuestring)
		{
			continue;
		}
		bool is_remote = false;
		RTNode* acp = resolve_acpi(acpi->valuestring, &is_remote);
		if (acp && acp->ty == RT_ACP)
		{
			acop = (acop | get_acop_origin(o2pt, corigin, acp, 0));
		}
		if (is_remote)
			free_rtnode(acp);
	}

	return acop;
}

int get_acop_macp(oneM2MPrimitive* o2pt, RTNode* rtnode)
{
	int acop = 0;
	logger("UTIL", LOG_LEVEL_DEBUG, "get_acop_macp : %s", o2pt->fr);
	char* origin = o2pt->fr;
#ifdef ADMIN_AE_ID
	if (origin && !strcmp(origin, ADMIN_AE_ID))
	{
		return ALL_ACOP;
	}
#endif

	cJSON* macp = cJSON_GetObjectItem(rtnode->obj, "macp");
	if (!macp)
		return 0;

	acop = get_acop_from_acpi_list(o2pt, origin, macp);
	return acop;
}

int check_acco(cJSON* accos, char* ip)
{
	cJSON* acco = NULL;
	if (!accos)
		return 1;
	if (cJSON_GetArraySize(accos) == 0)
		return 1;
	if (!ip)
		return 1;
	cJSON* pjson = NULL;
	char* ip_str = NULL;
	int res = 0;
	struct in_addr addr, addr2;
	char* subnet_ptr;
	int mask = 0xFFFFFFFF;
	cJSON* acip;
	cJSON* ipv4;
	cJSON_ArrayForEach(acco, accos)
	{
		acip = cJSON_GetObjectItem(acco, "acip");
		ipv4 = cJSON_GetObjectItem(acip, "ipv4");

		cJSON_ArrayForEach(pjson, ipv4)
		{
			ip_str = strdup(pjson->valuestring);
			mask = 1;

			subnet_ptr = strchr(ip_str, '/');

			if (subnet_ptr)
			{
				subnet_ptr[0] = '\0';
				subnet_ptr++;
				for (int i = 0; i < atoi(subnet_ptr) - 1; i++)
				{
					mask = mask << 1;
					mask = mask | 1;
				}

				res = inet_pton(AF_INET, ip_str, &addr);
				if (res == 0)
				{
					logger("UTIL", LOG_LEVEL_DEBUG, "check_acco/ipv4 : %s is not valid ipv4 address", ip_str);
					free(ip_str);
					ip_str = NULL;
					continue;
				}
				else if (res == -1)
				{
					logger("UTIL", LOG_LEVEL_DEBUG, "check_acco/ipv4 : inet_pton error");
					free(ip_str);
					ip_str = NULL;
					continue;
				}

				res = inet_pton(AF_INET, ip, &addr2);
				if (res == 0)
				{
					logger("UTIL", LOG_LEVEL_DEBUG, "check_acco/ipv4 : %s is not valid ipv4 address", ip);
					free(ip_str);
					ip_str = NULL;
					continue;
				}
				else if (res == -1)
				{
					logger("UTIL", LOG_LEVEL_DEBUG, "check_acco/ipv4 : inet_pton error");
					free(ip_str);
					ip_str = NULL;
					continue;
				}
				logger("UTIL", LOG_LEVEL_DEBUG, "addr & mask : %X, addr2 & mask : %X", (addr.s_addr & mask), (addr2.s_addr & mask));

				if ((addr.s_addr & mask) == (addr2.s_addr & mask))
				{
					free(ip_str);
					return 1;
				}
			}
			else
			{
				if (!strcmp(ip_str, ip))
				{
					free(ip_str);
					return 1;
				}
			}

			free(ip_str);
		}
	}
	return 0;
}

/**
 * @brief get acop from acp
 * @param o2pt oneM2MPrimitive
 * @param acp_rtnode acp resource node
 * @param flag 1 : pvs, 0 : pv
 * @return acop
 */
static bool acor_matches_group_member(char* acor_ptr, char* origin)
{
	if (!acor_ptr || !origin)
		return false;

	RTNode* grp_rtnode = find_rtnode(acor_ptr);
	if (!grp_rtnode || grp_rtnode->ty != RT_GRP)
		return false;

	cJSON* mid = cJSON_GetObjectItem(grp_rtnode->obj, "mid");
	return cJSON_IsArray(mid) && cJSON_getArrayIdx(mid, origin) != -1;
}

int get_acop_origin(oneM2MPrimitive* o2pt, char* origin, RTNode* acp_rtnode, int flag)
{
	int ret_acop = 0, cnt = 0;
	cJSON* acp = acp_rtnode->obj;

	cJSON* privilege = NULL;
	cJSON* acr = NULL;
	cJSON* acor = NULL;
	bool found = false;
	char* asterisk = NULL;

#ifdef ADMIN_AE_ID
	if (origin && !strcmp(origin, ADMIN_AE_ID))
	{
		return ALL_ACOP;
	}
#endif

	if (flag)
	{
		privilege = cJSON_GetObjectItem(acp, "pvs");
		logger("UTIL", LOG_LEVEL_DEBUG, "pvs");
	}
	else
	{
		privilege = cJSON_GetObjectItem(acp, "pv");
		logger("UTIL", LOG_LEVEL_DEBUG, "pv");
	}

	char* acor_ptr = NULL;

	cJSON_ArrayForEach(acr, cJSON_GetObjectItem(privilege, "acr"))
	{
		cJSON_ArrayForEach(acor, cJSON_GetObjectItem(acr, "acor"))
		{
			acor_ptr = acor->valuestring;
			if (strncmp(acor_ptr, "/" CSE_BASE_RI "/", strlen(CSE_BASE_RI) + 2) == 0)
			{
				acor_ptr += strlen(CSE_BASE_RI) + 2;
			}
			if ((asterisk = strchr(acor_ptr, '*')))
			{
				if (!strncmp(acor_ptr, origin, asterisk - acor_ptr) && !strcmp(asterisk + 1, origin + strlen(origin) - strlen(asterisk + 1)))
				{
					if (check_acco(cJSON_GetObjectItem(acr, "acco"), o2pt->ip))
					{
						ret_acop = (ret_acop | cJSON_GetObjectItem(acr, "acop")->valueint);
					}
					break;
				}
			}
			else if (!strcmp(acor_ptr, origin))
			{
				if (check_acco(cJSON_GetObjectItem(acr, "acco"), o2pt->ip))
				{
					ret_acop = (ret_acop | cJSON_GetObjectItem(acr, "acop")->valueint);
				}
				break;
			}
			else if (acor_matches_group_member(acor_ptr, origin))
			{
				if (check_acco(cJSON_GetObjectItem(acr, "acco"), o2pt->ip))
				{
					ret_acop = (ret_acop | cJSON_GetObjectItem(acr, "acop")->valueint);
				}
				break;
			}
			else if (!strcmp(acor_ptr, "all"))
			{
				if (check_acco(cJSON_GetObjectItem(acr, "acco"), o2pt->ip))
				{
					ret_acop = (ret_acop | cJSON_GetObjectItem(acr, "acop")->valueint);
				}
				break;
			}

			logger("UTIL", LOG_LEVEL_DEBUG, "ret_acop: %d", ret_acop);
		}
	}
	logger("UTIL", LOG_LEVEL_DEBUG, "get_acop_origin [%s]: %d", origin, ret_acop);
	return ret_acop;
}

int has_privilege(oneM2MPrimitive* o2pt, char* acpi, ACOP acop)
{
	char* origin = o2pt->fr;
	if (!origin)
		return 0;
	if (!acpi)
		return 1;

	bool is_remote = false;
	RTNode* acp = resolve_acpi(acpi, &is_remote);
	int result = get_acop_origin(o2pt, origin, acp, 0);
	if (is_remote)
		free_rtnode(acp);
	if ((result & acop) == acop)
	{
		return 1;
	}
	return 0;
}

int check_acpi_update_privilege(oneM2MPrimitive* o2pt, RTNode* target_rtnode)
{
	if (!o2pt || !target_rtnode || !target_rtnode->obj)
	{
		return o2pt ? deny_privilege(o2pt) : -1;
	}

#ifdef ADMIN_AE_ID
	if (o2pt->fr && !strcmp(o2pt->fr, ADMIN_AE_ID))
	{
		return 0;
	}
#endif

	char* origin = get_normalized_originator(o2pt);
	if (!origin)
	{
		return deny_privilege(o2pt);
	}

	cJSON* current_acpi = cJSON_GetObjectItem(target_rtnode->obj, "acpi");
	if (!current_acpi || cJSON_IsNull(current_acpi))
	{
		/* No explicit current reference: use the resource's implicit/default policy. */
		return check_privilege(o2pt, target_rtnode, ACOP_UPDATE);
	}

	if (!cJSON_IsArray(current_acpi) || cJSON_GetArraySize(current_acpi) == 0)
	{
		return deny_privilege(o2pt);
	}

	/*
	 * TS-0001 authorizes an acpi change through selfPrivileges of at least
	 * one ACP referenced before the UPDATE.  The replacement list's pv/pvs
	 * is not an authorization input for this operation.
	 */
	cJSON* acpi = NULL;
	cJSON_ArrayForEach(acpi, current_acpi)
	{
		if (!cJSON_IsString(acpi) || !acpi->valuestring)
		{
			continue;
		}

		bool is_remote = false;
		RTNode* acp = resolve_acpi(acpi->valuestring, &is_remote);
		int pvs_acop = (acp && acp->ty == RT_ACP) ? get_acop_origin(o2pt, origin, acp, 1) : 0;
		if (is_remote)
			free_rtnode(acp);
		if ((pvs_acop & ACOP_UPDATE) == ACOP_UPDATE)
		{
			return 0;
		}
	}

	return deny_privilege(o2pt);
}

int check_rn_duplicate(oneM2MPrimitive* o2pt, RTNode* rtnode)
{
	if (!rtnode)
		return 0;
	cJSON* root = o2pt->request_pc;
	cJSON* resource, * rn;

	resource = getResource(root, o2pt->ty);

#if MONO_THREAD == 0
	pthread_mutex_lock(&main_lock);
#endif
	RTNode* child = rtnode->child;
	bool flag = false;

	rn = cJSON_GetObjectItem(resource, "rn");
	if (rn)
	{
		char* resource_name = rn->valuestring;
		while (child)
		{
			if (!strcmp(child->rn, resource_name))
			{
				flag = true;
				break;
			}
			child = child->sibling_right;
		}
#if ALLOW_CIN_RN
		if (o2pt->ty == RT_CIN)
		{
			if (db_check_cin_rn_dup(rn->valuestring, cJSON_GetObjectItem(rtnode->obj, "ri")->valuestring))
			{
				flag = true;
			}
		}
#endif
	}
#if MONO_THREAD == 0
	pthread_mutex_unlock(&main_lock);
#endif

	if (flag)
	{
		handle_error(o2pt, RSC_CONFLICT, "attribute `rn` is duplicated");
		return -1;
	}

	return 0;
}

int check_aei_duplicate(oneM2MPrimitive* o2pt, RTNode* rtnode)
{
	if (!rtnode)
		return 0;

	char aei[1024] = {
		'\0',
	};
	if (!o2pt->fr)
	{
		return 0;
	}

	strcat(aei, o2pt->fr);
	logger("UTIL", LOG_LEVEL_DEBUG, "check_aei_duplicate : %s", aei);
#if MONO_THREAD == 0
	pthread_mutex_lock(&main_lock);
#endif
	RTNode* child = rtnode->child;

	while (child)
	{
		if (child->ty != RT_AE)
		{
			child = child->sibling_right;
			continue;
		}
		if (!strcmp(get_ri_rtnode(child), aei))
		{
			handle_error(o2pt, RSC_ORIGINATOR_HAS_ALREADY_REGISTERD, "attribute `aei` is duplicated");
#if MONO_THREAD == 0
			pthread_mutex_unlock(&main_lock);
#endif
			return -1;
		}
		child = child->sibling_right;
	}
#if MONO_THREAD == 0
	pthread_mutex_unlock(&main_lock);
#endif

	return 0;
}

int check_payload_empty(oneM2MPrimitive* o2pt)
{
	if (!o2pt->request_pc)
	{
		handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "payload is empty");
		return -1;
	}
	return 0;
}

int check_rn_invalid(oneM2MPrimitive* o2pt, ResourceType ty)
{
	cJSON* root = o2pt->request_pc;
	cJSON* resource, * rn;

	resource = getResource(root, ty);

	rn = cJSON_GetObjectItem(resource, "rn");
	if (!rn)
		return 0;
	char* resource_name = rn->valuestring;
	int len_resource_name = strlen(resource_name);

	for (int i = 0; i < len_resource_name; i++)
	{
		if (!is_rn_valid_char(resource_name[i]))
		{
			handle_error(o2pt, RSC_BAD_REQUEST, "attribute `rn` is invalid");
			return -1;
		}
	}

	return 0;
}

bool is_rn_valid_char(char c)
{
	return ((48 <= c && c <= 57) || (65 <= c && c <= 90) || (97 <= c && c <= 122) || (c == '_' || c == '-'));
}

int check_resource_type_equal(oneM2MPrimitive* o2pt)
{
	// Skip validation for FCIN - it will be rejected later with OPERATION_NOT_ALLOWED
	if (o2pt->ty == RT_FCIN)
	{
		return 0;
	}

	if (o2pt->ty != parse_object_type_cjson(o2pt->request_pc))
	{
		handle_error(o2pt, RSC_BAD_REQUEST, "resource type is invalid");
		return -1;
	}
	return 0;
}

int check_resource_type_invalid(oneM2MPrimitive* o2pt)
{
	if (o2pt->ty == RT_MIXED)
	{
		handle_error(o2pt, RSC_BAD_REQUEST, "resource type is missing or invalid");
		return -1;
	}
	else if (o2pt->ty == RT_CSE)
	{
		handle_error(o2pt, RSC_OPERATION_NOT_ALLOWED, "resource type can't be 5(CSEBase)");
		return -1;
	}
	return 0;
}

ACOP op_to_acop(Operation op)
{
	switch (op)
	{
	case OP_CREATE:
		return ACOP_CREATE;
	case OP_RETRIEVE:
		return ACOP_RETRIEVE;
	case OP_UPDATE:
		return ACOP_UPDATE;
	case OP_DELETE:
		return ACOP_DELETE;
	case OP_DISCOVERY:
		return ACOP_DISCOVERY;
	case OP_NOTIFY:
		return ACOP_NOTIFY;
	default:
		return 0;
	}
}

RVI to_rvi(char* str)
{
	if (!str)
		return RVI_NONE;
	if (!strcmp(str, "2a"))
	{
		return RVI_2a;
	}
	if (!strcmp(str, "3"))
	{
		return RVI_3;
	}
	if (!strcmp(str, "1"))
	{
		return RVI_1;
	}
	if (!strcmp(str, "2"))
	{
		return RVI_2;
	}
	if (!strcmp(str, "4"))
	{
		return RVI_4;
	}
	if (!strcmp(str, "5"))
	{
		return RVI_5;
	}

	return RVI_NONE;
}

char* from_rvi(RVI rvi)
{
	switch (rvi)
	{
	case RVI_1:
		return "1";
	case RVI_2:
		return "2";
	case RVI_2a:
		return "2a";
	case RVI_3:
		return "3";
	case RVI_4:
		return "4";
	case RVI_5:
		return "5";
	default:
		return NULL;
	}
}

bool is_blank_string(const char *s)
{
    if (s == NULL) {
        return true;
    }

    while (*s) {
        if (!isspace((unsigned char)*s)) {
            return false;
        }
        s++;
    }

    return true;
}

/**
 * @brief set rsc and error msg to oneM2MPrimitive
 * @param o2pt oneM2MPrimitive
 * @param rsc error code
 * @param err error message
 * @return error code
 */
int handle_error(oneM2MPrimitive* o2pt, int rsc, char* err)
{
	logger("UTIL", LOG_LEVEL_INFO, err);
	cJSON* root = cJSON_CreateObject();
	o2pt->rsc = rsc;
	o2pt->errFlag = true;
	cJSON_AddItemToObject(root, "m2m:dbg", cJSON_CreateString(err));
	if (o2pt->response_pc)
		cJSON_Delete(o2pt->response_pc);
	o2pt->response_pc = root;
	return rsc;
}

bool isUriFopt(char* str)
{
	char* s;
	if (!str)
		return false;
	s = strrchr(str, '/');
	if (!s)
		return false;
	return !strcmp(s, "/fopt");
}

bool endswith(char* str, char* match)
{
	size_t str_len = 0;
	size_t match_len = 0;
	if (!str || !match)
		return false;

	str_len = strlen(str);
	match_len = strlen(match);

	if (!str_len || !match_len)
		return false;

	return strncmp(str + str_len - match_len, match, match_len);
}

/**
 * @brief make response for each rcn
 * @param o2pt oneM2MPrimitive
 * @param target_rtnode target resource node
 * @return 0 if success, -1 if fail
 */
int make_response_body(oneM2MPrimitive* o2pt, RTNode* target_rtnode)
{
	bool limited = false;
	if (o2pt->rcn == RCN_NOTHING)
	{
		return 0;
	}

	cJSON* root = NULL;
	cJSON* pjson = NULL, * pjson2 = NULL, * pjson3 = NULL;
	int lim = DEFAULT_DISCOVERY_LIMIT;
	int ofst = 0;
	int lvl = 99999;
	int rsc = 0;
	RTNode* remote = NULL;

	if ((pjson = cJSON_GetObjectItem(o2pt->fc, "lim")))
	{
		lim = pjson->valueint;
		limited = true;
	}
	if ((pjson = cJSON_GetObjectItem(o2pt->fc, "ofst")))
	{
		ofst = pjson->valueint;
	}
	if ((pjson = cJSON_GetObjectItem(o2pt->fc, "lvl")))
	{
		lvl = pjson->valueint;
	}

	root = cJSON_CreateObject();
	switch (o2pt->rcn)
	{
	case RCN_NOTHING:
		cJSON_Delete(root);
		root = NULL;
		break;
	case RCN_ATTRIBUTES:
		if (target_rtnode->ty == RT_FCNT || target_rtnode->ty == RT_FCNTA)
		{
			// For FlexContainer, resolve the SDT shortname from `cnd`
			char kbuf[128];
			const char *key = fcnt_key(target_rtnode->obj, target_rtnode->ty, kbuf, sizeof(kbuf));
			cJSON *fcnt_copy = cJSON_Duplicate(target_rtnode->obj, true);
			sanitize_fcnt_response(fcnt_copy);
			cJSON_AddItemToObject(root, key, fcnt_copy);
		}
		else if (target_rtnode->ty == RT_FCIN)
		{
			const char *key = get_resource_key(RT_FCIN);
			if (target_rtnode->parent && target_rtnode->parent->ty == RT_FCNT)
			{
				key = get_fcin_response_key(target_rtnode->parent->obj);
			}
			char *debug_str = cJSON_PrintUnformatted(target_rtnode->obj);
			logger("UTIL", LOG_LEVEL_DEBUG, "make_response_body FCIN: target_rtnode->obj = %s", debug_str);
			free(debug_str);
			cJSON *fci_copy = cJSON_Duplicate(target_rtnode->obj, true);
			cJSON_AddItemToObject(root, key, fci_copy);
		}
		else
		{
			cJSON_AddItemToObject(root, get_resource_key(target_rtnode->ty), cJSON_Duplicate(target_rtnode->obj, true));
		}
		break;
	case RCN_HIERARCHICAL_ADDRESS:
		cJSON_AddItemToObject(root, "m2m:uri", cJSON_CreateString(target_rtnode->uri));
		break;
	case RCN_HIERARCHICAL_ADDRESS_ATTRIBUTES:
		pjson = cJSON_CreateObject();
		{
			cJSON *haa_copy = cJSON_Duplicate(target_rtnode->obj, true);
			if (target_rtnode->ty == RT_FCNT) sanitize_fcnt_response(haa_copy);
			cJSON_AddItemToObject(pjson, get_resource_key(target_rtnode->ty), haa_copy);
		}
		cJSON_AddItemToObject(pjson, "uri", cJSON_CreateString(target_rtnode->uri));
		cJSON_AddItemToObject(root, "m2m:rce", pjson);
		break;
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCES:
#if MONO_THREAD == 0
		pthread_mutex_lock(&main_lock);
#endif
		build_rcn4(o2pt, target_rtnode, root, ofst, lim, lvl);
#if MONO_THREAD == 0
		pthread_mutex_unlock(&main_lock);
#endif
		break;
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES:
		build_rcn5(o2pt, target_rtnode, root, ofst, lim, lvl);
		break;
	case RCN_CHILD_RESOURCE_REFERENCES:
#if MONO_THREAD == 0
		pthread_mutex_lock(&main_lock);
#endif
		build_rcn6(o2pt, target_rtnode, root, ofst, lim, lvl);
#if MONO_THREAD == 0
		pthread_mutex_unlock(&main_lock);
#endif
		break;
	case RCN_ORIGINAL_RESOURCE:
	{
		// announced resource types live in [10000, 20000); virtual resources
		// (RT_FCNT_LA/OL = 2005x) are >= 20000 and are not announced.
		if (target_rtnode->ty < 10000 || target_rtnode->ty >= 20000)
		{
			cJSON_Delete(root);
			return handle_error(o2pt, RSC_BAD_REQUEST, "rcn 7 is not supported for non announced resources");
		}
		cJSON *lnk = cJSON_GetObjectItem(target_rtnode->obj, "lnk");
		if (!lnk || !cJSON_IsString(lnk) || !lnk->valuestring)
		{
			cJSON_Delete(root);
			return handle_error(o2pt, RSC_NOT_FOUND, "announced resource has no lnk");
		}
		rsc = RSC_NOT_FOUND;
		remote = get_remote_resource(lnk->valuestring, o2pt->fr, &rsc);
		if (!remote || rsc != RSC_OK)
		{
			if (remote) free_rtnode(remote);
			cJSON_Delete(root);
			return handle_error(o2pt, rsc, "original resource is not reachable");
		}
		cJSON_AddItemToObject(root, get_resource_key(remote->ty), cJSON_Duplicate(remote->obj, true));
		free_rtnode(remote);
		break;
	}
	case RCN_CHILD_RESOURCES:
#if MONO_THREAD == 0
		pthread_mutex_lock(&main_lock);
#endif
		build_rcn8(o2pt, target_rtnode, root, ofst, lim, lvl);
#if MONO_THREAD == 0
		pthread_mutex_unlock(&main_lock);
#endif
		break;
	case RCN_MODIFIED_ATTRIBUTES:
		if (!o2pt->request_pc)
		{
			cJSON_Delete(root);
			return handle_error(o2pt, RSC_INTERNAL_SERVER_ERROR, "Internal Server Error");
		}
		if (o2pt->op == OP_CREATE)
		{
			if (target_rtnode->ty == RT_FCNT || target_rtnode->ty == RT_FCNTA)
			{
				// For FlexContainer, resolve the SDT shortname from `cnd`
				char kbuf[128];
				const char *key = fcnt_key(target_rtnode->obj, target_rtnode->ty, kbuf, sizeof(kbuf));
				cJSON *fcnt_copy = cJSON_Duplicate(target_rtnode->obj, true);
				sanitize_fcnt_response(fcnt_copy);
				cJSON_AddItemToObject(root, key, fcnt_copy);
				pjson2 = cJSON_GetObjectItem(o2pt->request_pc, key);
				if (!pjson2) {
					// Try with m2m:fcnt key
					pjson2 = cJSON_GetObjectItem(o2pt->request_pc, get_resource_key(target_rtnode->ty));
				}
				pjson3 = cJSON_GetObjectItem(root, key);
			}
			else
			{
				cJSON_AddItemToObject(root, get_resource_key(target_rtnode->ty), cJSON_Duplicate(target_rtnode->obj, true));
				pjson2 = cJSON_GetObjectItem(o2pt->request_pc, get_resource_key(target_rtnode->ty));
				pjson3 = cJSON_GetObjectItem(root, get_resource_key(target_rtnode->ty));
			}
			// only what the CSE assigned or changed relative to the request
			if (pjson2 && pjson3) {
				cJSON_ReplaceItemInObject(root, pjson3->string, modified_attributes(pjson2, pjson3, pjson2));
			}
		}
		else
		{
			// UPDATE: replaced in update_onem2m_resource(), which holds the pre-update resource
			root = cJSON_Duplicate(o2pt->request_pc, true);
		}
		break;
	case RCN_SEMANTIC_CONTENT:
		break;
	case RCN_DISCOVERY_RESULT_REFERENCES:
		break;
	case RCN_PERMISSIONS:
		break;
	}

	if (o2pt->response_pc)
	{
		cJSON_Delete(o2pt->response_pc);
	}

	if (root)
	{

		o2pt->response_pc = root;
	}

	if (o2pt->cnst == CS_PARTIAL_CONTENT)
	{
		o2pt->cnot = ofst + lim;
	}
	else
	{
		if (limited)
			o2pt->cnst = CS_FULL_CONTENT;
	}
	return 0;
}

#define PI_MAP_SIZE 1024
typedef struct ChildSlot {
	int type;
    cJSON *obj;   // 이 pi를 부모로 갖는 노드의 cJSON 객체
    struct ChildSlot *next;  // 같은 pi를 갖는 형제들 chaining
} ChildSlot;

typedef struct PIEntry {
    const char  *pi;
    ChildSlot   *children;   // 이 pi를 부모로 갖는 노드들의 목록
    struct PIEntry *next;    // 버킷 chaining
} PIEntry;

typedef struct {
    PIEntry *buckets[PI_MAP_SIZE];
} PIMap;

static unsigned int hash_str(const char *s);
static void pimap_put(PIMap *m, const char *pi, cJSON *obj, int ty);
static ChildSlot* pimap_get(PIMap *m, const char *pi);
static void maps_free(PIMap *pi_map);
static PIMap* restruct_descendant_arr_to_hash(cJSON *descendant_arr);
static void attach_descendant_to_target(cJSON *parent_obj, cJSON *descendant_arr, PIMap *pi_map, const char *ri);
static void attach_orphans_to_target(cJSON *target_obj, cJSON *descendant_arr);

int make_response_body_retrieve(oneM2MPrimitive* o2pt, RTNode* target_rtnode, cJSON *target_obj, cJSON *descendant_arr) {
	cJSON *root = cJSON_CreateObject();
	cJSON *pjson = NULL;
	PIMap *pi_map = NULL;

	char target_kbuf[128];
	const char *target_key = get_resource_key(target_rtnode->ty);
	if (target_rtnode->ty == RT_FCNT || target_rtnode->ty == RT_FCNTA) {
		target_key = fcnt_key(target_rtnode->obj, target_rtnode->ty, target_kbuf, sizeof(target_kbuf));
	} else if (target_rtnode->ty == RT_FCIN && target_rtnode->parent && target_rtnode->parent->ty == RT_FCNT) {
		target_key = get_fcin_response_key(target_rtnode->parent->obj);
	}

	switch (o2pt->rcn) {
	// 0
	case RCN_NOTHING:
		cJSON_Delete(root);
		root = NULL;
		break;
	// 1
	case RCN_ATTRIBUTES:
		if (target_rtnode->ty == RT_FCNT)
		{
			cJSON *fcnt_copy = cJSON_Duplicate(target_obj, true);
			sanitize_fcnt_response(fcnt_copy);
			cJSON_AddItemToObject(root, target_key, fcnt_copy);
		}
		else if (target_rtnode->ty == RT_FCIN)
		{
			char *debug_str = cJSON_PrintUnformatted(target_obj);
			logger("UTIL", LOG_LEVEL_DEBUG, "make_response_body FCIN: target_obj = %s", debug_str);
			free(debug_str);
			cJSON *fci_copy = cJSON_Duplicate(target_obj, true);
			cJSON_AddItemToObject(root, target_key, fci_copy);
		}
		else {
			cJSON_AddItemToObject(root, target_key, target_obj);
		}
		break;
	// 4
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCES:
		pi_map = restruct_descendant_arr_to_hash(descendant_arr);
		attach_descendant_to_target(target_obj, descendant_arr, pi_map, get_ri_rtnode(target_rtnode));
		attach_orphans_to_target(target_obj, descendant_arr);

		cJSON_AddItemToObject(root, target_key, target_obj);

		cJSON_Delete(descendant_arr);
		maps_free(pi_map);
		break;
	// 5
	case RCN_ATTRIBUTES_AND_CHILD_RESOURCE_REFERENCES:
		cJSON_AddItemToObject(target_obj, "ch", descendant_arr);
		cJSON_AddItemToObject(root, target_key, target_obj);
		break;
	// 6
	case RCN_CHILD_RESOURCE_REFERENCES:
		cJSON *rrf = cJSON_CreateObject();
		cJSON_AddItemToObject(rrf, "rrf", descendant_arr);
		cJSON_AddItemToObject(root, "m2m:rrl", rrf);
		break;
	// 7 - follow `lnk` and return the original (non-announced) resource
	case RCN_ORIGINAL_RESOURCE:
	{
		// announced types are in [10000, 20000); virtual resources (2005x) are not announced
		if (target_rtnode->ty < 10000 || target_rtnode->ty >= 20000)
		{
			if (target_obj) cJSON_Delete(target_obj);
			cJSON_Delete(root);
			return handle_error(o2pt, RSC_BAD_REQUEST, "rcn 7 is not supported for non announced resources");
		}
		cJSON *lnk = cJSON_GetObjectItem(target_rtnode->obj, "lnk");
		if (!lnk || !cJSON_IsString(lnk) || !lnk->valuestring)
		{
			if (target_obj) cJSON_Delete(target_obj);
			cJSON_Delete(root);
			return handle_error(o2pt, RSC_NOT_FOUND, "announced resource has no lnk");
		}
		int orsc = RSC_NOT_FOUND;
		RTNode *orig = get_remote_resource(lnk->valuestring, o2pt->fr, &orsc);
		if (target_obj) cJSON_Delete(target_obj);
		if (!orig || orsc != RSC_OK)
		{
			if (orig) free_rtnode(orig);
			cJSON_Delete(root);
			return handle_error(o2pt, orsc, "original resource is not reachable");
		}
		cJSON_AddItemToObject(root, get_resource_key(orig->ty), cJSON_Duplicate(orig->obj, true));
		free_rtnode(orig);
		break;
	}
	// 8
	case RCN_CHILD_RESOURCES:
		if (target_obj) {
			cJSON_Delete(target_obj);
		}
		target_obj = cJSON_CreateObject();
		pi_map = restruct_descendant_arr_to_hash(descendant_arr);
		attach_descendant_to_target(target_obj, descendant_arr, pi_map, get_ri_rtnode(target_rtnode));
		attach_orphans_to_target(target_obj, descendant_arr);

		// target_obj here is a bare scaffold (rcn=8 omits the target's own attributes) —
		// target_key was already resolved from the live tree node up front, not this.
		cJSON_AddItemToObject(root, target_key, target_obj);

		cJSON_Delete(descendant_arr);
		maps_free(pi_map);
		break;
	// 11
	case RCN_DISCOVERY_RESULT_REFERENCES:
		cJSON_AddItemToObject(root, "m2m:uril", descendant_arr);
		break;

	// rcn 10, 12는 아직 미구현.
	}

	if (o2pt->response_pc) {
		cJSON_Delete(o2pt->response_pc);
	}
	if (root) {
		o2pt->response_pc = root;
	}

	int lim = DEFAULT_DISCOVERY_LIMIT;
	int ofst = 0;
	bool limited = false;

	if ((pjson = cJSON_GetObjectItem(o2pt->fc, "lim")))
	{
		lim = pjson->valueint;
		limited = true;
	}
	if ((pjson = cJSON_GetObjectItem(o2pt->fc, "ofst")))
	{
		ofst = pjson->valueint;
	}

	if (o2pt->cnst == CS_PARTIAL_CONTENT)
	{
		o2pt->cnot = ofst + lim;
	}
	else
	{
		if (limited)
			o2pt->cnst = CS_FULL_CONTENT;
	}

	return 0;
}

cJSON *build_target_resource(oneM2MPrimitive* o2pt, RTNode* target_rtnode)
{
	logger("TEST", LOG_LEVEL_DEBUG, "build_target_resource: target_rtnode->uri = %s", target_rtnode->uri);
	// 추후에 상세 내용 중 일부만 응답하는 경우가 생길 수 있으므로 함수로 뺌, 현재는 전체를 복제하여 반환
	return cJSON_Duplicate(target_rtnode->obj, true);
}

/* ── 해시 함수 (djb2) ── */
static unsigned int hash_str(const char *s) {
    unsigned int h = 5381;
    while (*s) h = ((h << 5) + h) ^ (unsigned char)*s++;
    return h % PI_MAP_SIZE;
}

/* ── PIMap 삽입 / 조회 ── */
static void pimap_put(PIMap *m, const char *pi, cJSON *obj, int ty) {
    unsigned int b = hash_str(pi);
	PIEntry *e;
	ChildSlot *cs;
    // 이미 pi 엔트리 있으면 children 앞에 추가
    for (e = m->buckets[b]; e; e = e->next) {
        if (!strcmp(e->pi, pi)) {
            cs = malloc(sizeof(ChildSlot));
            cs->obj = obj;
			cs->type = ty;
            cs->next = e->children;
            e->children = cs;
            return;
        }
    }

    // 없으면 새 PIEntry 생성
    e  = malloc(sizeof(PIEntry));
	cs = malloc(sizeof(ChildSlot));
	cs->obj = obj;
	cs->type = ty;
	cs->next = NULL;
    e->pi       = pi;
    e->children = cs;
    e->next     = m->buckets[b];
    m->buckets[b] = e;
}

static ChildSlot* pimap_get(PIMap *m, const char *pi) {
    unsigned int b = hash_str(pi);
    for (PIEntry *e = m->buckets[b]; e; e = e->next)
        if (!strcmp(e->pi, pi)) return e->children;
    return NULL;
}

/* ── 해시맵 메모리 해제 ── */
static void maps_free(PIMap *pi_map) {
    for (int i = 0; i < PI_MAP_SIZE; i++) {
        PIEntry *e = pi_map->buckets[i];
        while (e) {
            ChildSlot *cs = e->children;
            while (cs) { ChildSlot *n = cs->next; free(cs); cs = n; }
            PIEntry *n = e->next; free(e); e = n;
        }
    }
}

static PIMap* restruct_descendant_arr_to_hash(cJSON *descendant_arr) {
	PIMap *pi_map = calloc(1, sizeof(PIMap));
	cJSON *item;
	cJSON_ArrayForEach(item, descendant_arr) {
		int ty = (int)(cJSON_GetObjectItem(item, "ty")->valuedouble);
		cJSON *pi = cJSON_GetObjectItem(item, "pi");
		cJSON *obj = cJSON_GetObjectItem(item, "obj");

		pimap_put(pi_map, pi->valuestring, obj, ty);
	}
	return pi_map;
}
static void attach_descendant_to_target(cJSON *parent_obj, cJSON *descendant_arr, PIMap *pi_map, const char *ri) {
	ChildSlot *children = pimap_get(pi_map, ri);
	char *key;
	if (!children) return;

	for (ChildSlot *cs = children; cs; cs = cs->next) {
		if (cs->type == RT_FCNT) {
			flatten_fcnt_response(cs->obj);
			key = (char*)get_fcnt_response_key(cs->obj, cs->type);
		} else if (cs->type == RT_FCIN) {
			flatten_fcnt_response(cs->obj);
			key = (char*)get_fcin_response_key(parent_obj);
		} else {
			key = get_resource_key(cs->type);
		}
		cJSON *arr = cJSON_GetObjectItem(parent_obj, key);

		if (arr) {
			cJSON* detached = cJSON_DetachItemViaPointer(descendant_arr, cs->obj);
			cJSON_AddItemToArray(arr, detached);
		} else {
			arr = cJSON_CreateArray();
			cJSON* detached = cJSON_DetachItemViaPointer(descendant_arr, cs->obj);
			cJSON_AddItemToObject(parent_obj, key, arr);
			cJSON_AddItemToArray(arr, detached);
		}

		attach_descendant_to_target(cs->obj, descendant_arr, pi_map, cJSON_GetObjectItem(cs->obj, "ri")->valuestring);
	}
	return;
}

static void attach_orphans_to_target(cJSON *target_obj, cJSON *descendant_arr) {
	cJSON *item;
	cJSON_ArrayForEach(item, descendant_arr) {
		cJSON *obj = cJSON_GetObjectItem(item, "obj");
		if (!obj) continue;
		cJSON *ty_json = cJSON_GetObjectItem(item, "ty");
		if (!ty_json) continue;
		int ty = (int)ty_json->valuedouble;
		char *key;
		if (ty == RT_FCNT) {
			flatten_fcnt_response(obj);
			key = (char*)get_fcnt_response_key(obj, ty);
		} else if (ty == RT_FCIN) {
			flatten_fcnt_response(obj);
			key = get_resource_key(ty);
		} else {
			key = get_resource_key(ty);
		}
		cJSON *arr = cJSON_GetObjectItem(target_obj, key);
		cJSON *detached = cJSON_DetachItemViaPointer(item, obj);
		if (!arr) {
			arr = cJSON_CreateArray();
			cJSON_AddItemToObject(target_obj, key, arr);
		}
		cJSON_AddItemToArray(arr, detached);
	}
}

cJSON* get_descendants_by_tree(oneM2MPrimitive* o2pt, RTNode* rtnode) {
	return NULL;
}

int handle_csy(cJSON* grp, cJSON* mid, int csy, int i)
{
	cJSON* mt = cJSON_GetObjectItem(grp, "mt");
	cJSON* cnm = cJSON_GetObjectItem(grp, "cnm");

	switch (csy)
	{
	case CSY_ABANDON_MEMBER:
		cJSON_DeleteItemFromArray(mid, i);
		cJSON_SetNumberValue(cnm, cnm->valueint - 1);
		break;
	case CSY_ABANDON_GROUP:
		return RSC_GROUPMEMBER_TYPE_INCONSISTENT;

	case CSY_SET_MIXED:
		cJSON_SetNumberValue(mt, RT_MIXED);
		break;
	}
	return 0;
}

bool isMinDup(char** mid, int idx, char* new_mid)
{
	if (!mid)
		return true;
	if (!new_mid)
		return true;

	for (int i = 0; i < idx; i++)
	{
		if (mid[i] != 0 && !strcmp(mid[i], new_mid))
			return true;
	}
	return false;
}

void remove_mid(char** mid, int idx, int cnm)
{
	char* del = mid[idx];
	for (int i = idx; i < cnm - 1; i++)
	{
		mid[i] = mid[i + 1];
	}
	// if(mid[cnm-1]) free(mid[cnm-1]);
	mid[cnm - 1] = NULL;
	if (idx != cnm - 1)
		free(del);
	del = NULL;
}

bool isSPIDLocal(char* address)
{
	if (!address) return false;
	if (address[0] != '/' || address[1] != '/') return false;

	// "//spid/..." 에서 spid 추출 (원본 불변)
	const char* start = address + 2;
	const char* slash = strchr(start, '/');
	size_t len = slash ? (size_t)(slash - start) : strlen(start);

	char spid[128];
	if (len == 0 || len >= sizeof(spid)) return false;
	memcpy(spid, start, len);
	spid[len] = '\0';

	return strcmp(spid, CSE_BASE_SP_ID) == 0;
}

bool isSpRelativeLocal(char* address)
{
	if (!address) return false;
	if (address[0] != '/') return false;

	const char* start = address + 1;
	const char* slash = strchr(start, '/');
	size_t len = slash ? (size_t)(slash - start) : strlen(start);

	char cseid[128];
	if (len == 0 || len >= sizeof(cseid)) return false;
	memcpy(cseid, start, len);
	cseid[len] = '\0';

	return strcmp(cseid, CSE_BASE_RI) == 0 || strcmp(cseid, CSE_BASE_NAME) == 0;
}

/**
 * @brief Convert an address of a resource hosted here to SP-relative form, so a
 *        remote CSE resolves it against this CSE instead of its own tree.
 *        CSE-relative gets our CSE-ID prefixed, absolute within our SP drops the
 *        SP-ID; SP-relative and other-SP absolute addresses are returned as is.
 * @return heap-allocated address (caller frees), or NULL if `address` is NULL
 */
char* toSpRelative(char* address)
{
	if (!address) return NULL;

	char buf[1024];
	switch (checkResourceAddressingType(address))
	{
	case CSE_RELATIVE:
		snprintf(buf, sizeof(buf), "/%s/%s", CSE_BASE_RI, address);
		return strdup(buf);
	case ABSOLUTE:
		if (isSPIDLocal(address))
		{
			char* cse = strchr(address + 2, '/');
			if (cse) return strdup(cse);
		}
		return strdup(address);
	default:
		return strdup(address);
	}
}

int rsc_to_http_status(int rsc, char** msg)
{
	switch (rsc)
	{
	case RSC_OK:
	case RSC_DELETED:
	case RSC_UPDATED:
		*msg = "OK";
		return 200;

	case RSC_CREATED:
		*msg = "Created";
		return 201;

	case RSC_ACCEPTED:
	case RSC_ACCEPTED_NONBLOCKING_REQUEST_SYNCH:
	case RSC_ACCEPTED_NONBLOCKING_REQUEST_ASYNCH:
		*msg = "Accepted";
		return 202;

	case RSC_BAD_REQUEST:
	case RSC_CONTENTS_UNACCEPTABLE:
	case RSC_GROUPMEMBER_TYPE_INCONSISTENT:
	case RSC_INVALID_SEMANTICS:
	case RSC_INVALID_TRIGGER_PURPOSE:
	case RSC_ILLEGAL_TRANSACTION_STATE_TRANSITION_ATTEMPTED:
	case RSC_ONTOLOGY_NOT_AVAILABLE:
	case RSC_INVALID_SPARQL_QUERY:
	case RSC_MAX_NUMBER_OF_MEMBER_EXCEEDED:
	case RSC_INVALID_ARGUMENTS:
	case RSC_INSUFFICIENT_ARGUMENTS:
		*msg = "Bad Request";
		return 400;

	case RSC_SUBSCRIPTION_CREATOR_HAS_NO_PRIVILEGE:
	case RSC_ORIGINATOR_HAS_NO_PRIVILEGE:
	case RSC_RECEIVER_HAS_NO_PRIVILEGES:
	case RSC_TARGET_NOT_SUBSCRIBABLE:
	case RSC_SUBSCRIPTION_HOST_HAS_NO_PRIVILEGE:
	case RSC_ORIGINATOR_HAS_NOT_REGISTERED:
	case RSC_SECURITY_ASSOCIATION_REQUIRED:
	case RSC_INVALID_CHILD_RESOURCETYPE:
	case RSC_NO_MEMBERS:
	case RSC_ESPRIM_UNSUPPORTED_OPTION:
	case RSC_ESPRIM_UNKNOWN_KEY_ID:
	case RSC_ESPRIM_UNKNOWN_ORIG_RAND_ID:
	case RSC_ESPRIM_UNKNOWN_RECV_RAND_ID:
	case RSC_ESPRIM_BAD_MAC:
	case RSC_ESPRIM_IMPERSONATION_ERROR:
	case RSC_ORIGINATOR_HAS_ALREADY_REGISTERD:
	case RSC_APP_RULE_VALIDATION_FAILED:
	case RSC_OPERATION_DENIED_BY_REMOTE_ENTITY:
	case RSC_SERVICE_SUBSCRIPTION_NOT_ESTABLISHED:
	case RSC_DISCOVERY_DENIED_BY_IPE:
		*msg = "Forbidden";
		return 403;

	case RSC_NOT_FOUND:
	case RSC_LINKED_SEMANTICS_NOT_AVAILABLE:
	case RSC_MASHUP_MEMBER_NOT_FOUND:
	case RSC_TARGET_NOT_REACHABLE:
		*msg = "Not Found";
		return 404;

	case RSC_OPERATION_NOT_ALLOWED:
		*msg = "Method Not Allowed";
		return 405;

	case RSC_NOT_ACCEPTABLE:
		*msg = "Not Acceptable";
		return 406;

	case RSC_GROUP_REQUEST_IDENTIFIER_EXISTS:
	case RSC_CONFLICT:
	case RSC_BLOCKING_SUBSCRIPTION_ALREADY_EXISTS:
		// case RSC_SOFTWARE_CAMPAIGN_CONFLICT:
	case RSC_ALREADY_EXISTS:
		// case RSC_UNABLE_TO_REPLACE_REQUEST:
		// case RSC_UNABLE_TO_RECALL_REQUEST:
		// case RSC_ALREADY_COMPLETE:
		// case RSC_MGMT_COMMAND_NOT_CANCELLABLE:
		*msg = "Conflict";
		return 409;

	case RSC_UNSUPPORTED_MEDIATYPE:
		*msg = "Unsupported Media Type";
		return 415;

	case RSC_INTERNAL_SERVER_ERROR:
	case RSC_SUBSCRIPTION_VERIFICATION_INITIATION_FAILED:
	case RSC_GROUP_MEMBERS_NOT_RESPONDED:
		// case RSC_ESPRIM_DECRYPTION_ERROR:
		// case RSC_ESPRIM_ENCRYPTION_ERROR:
		// case RSC_SPARQL_UPDATE_ERROR:
		// case RSC_JOIN_MULTICAST_GROUP_FAILED:
		// case RSC_LEAVE_MULTICAST_GROUP_FAILED:
	case RSC_CROSS_RESOURCE_OPERATION_FAILURE:
		// case RSC_ONTOLOGY_MAPPING_ALGORITHM_FAILED:
		// case RSC_ONTOLOGY_CONVERSION_FAILED:
		// case RSC_REASONING_PROCESSING_FAILED:
		// case RSC_MGMT_SESSION_CANNOT_BE_ESTABLISHED:
		// case RSC_MGMT_SESSION_ESTABLISHMENT_TIMEOUT:
		// case RSC_MGMT_CONVERSION_ERROR:
		// case RSC_MGMT_CANCELLATION_FAILED:
		// case RSC_NETWORK_QOS_CONFIG_ERROR:
		*msg = "Internal Server Error";
		return 500;

	case RSC_RELEASE_VERSION_NOT_SUPPORTED:
	case RSC_NOT_IMPLEMENTED:
	case RSC_SPECIALIZATION_SCHEMA_NOT_FOUND:
	case RSC_NON_BLOCKING_SYNCH_REQUEST_NOT_SUPPORTED:
		*msg = "Not Implemented";
		return 501;

	case RSC_REQUEST_TIMEOUT:
		// case RSC_EXTERNAL_OBJECT_NOT_REACHABLE_BEFORE_RQET_TIMEOUT:
		// case RSC_EXTERNAL_OBJECT_NOT_REACHABLE_BEFORE_OET_TIMEOUT:
		*msg = "Gateway Timeout";
		return 504;

	default:
		return 200;
	}
}

int rsc_to_coap_status(int rsc)
{
	switch (rsc)
	{
		// case RSC_ACCEPTED: // Not used
	case RSC_ACCEPTED_NONBLOCKING_REQUEST_SYNCH:
	case RSC_ACCEPTED_NONBLOCKING_REQUEST_ASYNCH:
	case RSC_CREATED:
		return 201; // 2.01 Created
	case RSC_DELETED:
		return 202; // 2.02 Deleted
		// case 2000: // OK for NOTIFY operation
	case RSC_UPDATED:
		return 204; // 2.04 Changed
	case RSC_OK:
		return 205; // 2.05 Content
	case RSC_BAD_REQUEST:
	case RSC_CONTENTS_UNACCEPTABLE:
	case RSC_GROUP_REQUEST_IDENTIFIER_EXISTS:
	case RSC_GROUPMEMBER_TYPE_INCONSISTENT:
	case RSC_ILLEGAL_TRANSACTION_STATE_TRANSITION_ATTEMPTED:
	case RSC_BLOCKING_SUBSCRIPTION_ALREADY_EXISTS:
	case RSC_ONTOLOGY_MAPPING_POLICY_NOT_MATCHED:
	case RSC_BAD_FACT_INPUTS_FOR_REASONING:
	case RSC_BAD_RULE_INPUTS_FOR_REASONING:
	case RSC_PRIMITIVE_PROFILE_BAD_REQUEST:
	case RSC_INVALID_SPARQL_QUERY:
	case RSC_ALREADY_EXISTS:
	case RSC_MAX_NUMBER_OF_MEMBER_EXCEEDED:
	case RSC_INVALID_CMDTYPE:
	case RSC_INVALID_ARGUMENTS:
	case RSC_INSUFFICIENT_ARGUMENTS:
	case RSC_ALREADY_COMPLETE:
	case RSC_MGMT_COMMAND_NOT_CANCELLABLE:
		return 400; // 4.00 Bad Request
	case RSC_INVALID_SEMANTICS:
	case RSC_INVALID_TRIGGER_PURPOSE:
		return 402; // 4.02 Bad Option
	case RSC_SUBSCRIPTION_CREATOR_HAS_NO_PRIVILEGE:
	case RSC_ORIGINATOR_HAS_NO_PRIVILEGE:
	case RSC_CONFLICT:
	case RSC_ORIGINATOR_HAS_NOT_REGISTERED:
	case RSC_SECURITY_ASSOCIATION_REQUIRED:
	case RSC_INVALID_CHILD_RESOURCETYPE:
	case RSC_NO_MEMBERS:
	case RSC_ESPRIM_UNSUPPORTED_OPTION:
	case RSC_ESPRIM_UNKNOWN_KEY_ID:
	case RSC_ESPRIM_UNKNOWN_ORIG_RAND_ID:
	case RSC_ESPRIM_UNKNOWN_RECV_RAND_ID:
	case RSC_ESPRIM_BAD_MAC:
	case RSC_ESPRIM_IMPERSONATION_ERROR:
	case RSC_ORIGINATOR_HAS_ALREADY_REGISTERD:
	case RSC_APP_RULE_VALIDATION_FAILED:
	case RSC_OPERATION_DENIED_BY_REMOTE_ENTITY:
	case RSC_SERVICE_SUBSCRIPTION_NOT_ESTABLISHED:
	case RSC_DISCOVERY_LIMIT_EXCEEDED:
	case RSC_PRIMITIVE_PROFILE_NOT_ACCESSIBLE:
	case RSC_UNAUTHORIZED_USER:
	case RSC_SERVICE_SUBSCRIPTION_NOT_ACTIVE:
	case RSC_SOFTWARE_CAMPAIGN_CONFLICT:
	case RSC_RECEIVER_HAS_NO_PRIVILEGES:
	case RSC_TARGET_NOT_SUBSCRIBABLE:
	case RSC_SUBSCRIPTION_HOST_HAS_NO_PRIVILEGE:
	case RSC_DISCOVERY_DENIED_BY_IPE:
	case RSC_TARGET_HAS_NO_SESSION_CAPABILITY:
	case RSC_SESSION_IS_ONLINE:
	case RSC_TRANSACTION_PROCESSING_IS_INCOMPLETE:
	case RSC_REQUESTED_ACTIVITY_PATTERN_NOT_PERMITTED:
		return 403; // 4.03 Forbidden
	case RSC_NOT_FOUND:
	case RSC_ONTOLOGY_NOT_AVAILABLE:
	case RSC_LINKED_SEMANTICS_NOT_AVAILABLE:
	case RSC_MASHUP_MEMBER_NOT_FOUND:
	case RSC_ONTOLOGY_MAPPING_ALGORITHM_NOT_AVAILABLE:
	case RSC_ONTOLOGY_MAPPING_NOT_AVAILABLE:
	case RSC_TARGET_NOT_REACHABLE:
	case RSC_REMOTE_ENTITY_NOT_REACHABLE:
	case RSC_EXTERNAL_OBJECT_NOT_REACHABLE:
	case RSC_EXTERNAL_OBJECT_NOT_FOUND:
		return 404; // 4.04 Not Found
	case RSC_OPERATION_NOT_ALLOWED:
		return 405; // 4.05 Method Not Allowed
	case RSC_NOT_ACCEPTABLE:
		return 406; // 4.06 Not Acceptable
	case RSC_UNSUPPORTED_MEDIATYPE:
		return 415; // 4.15 Unsupported Content-Format
	case RSC_INTERNAL_SERVER_ERROR:
	case RSC_SUBSCRIPTION_VERIFICATION_INITIATION_FAILED:
	case RSC_GROUP_MEMBERS_NOT_RESPONDED:
	case RSC_ESPRIM_DECRYPTION_ERROR:
	case RSC_ESPRIM_ENCRYPTION_ERROR:
	case RSC_SPARQL_UPDATE_ERROR:
	case RSC_JOIN_MULTICAST_GROUP_FAILED:
	case RSC_LEAVE_MULTICAST_GROUP_FAILED:
	case RSC_CROSS_RESOURCE_OPERATION_FAILURE:
	case RSC_ONTOLOGY_MAPPING_ALGORITHM_FAILED:
	case RSC_ONTOLOGY_CONVERSION_FAILED:
	case RSC_REASONING_PROCESSING_FAILED:
	case RSC_MGMT_SESSION_CANNOT_BE_ESTABLISHED:
	case RSC_MGMT_SESSION_ESTABLISHMENT_TIMEOUT:
	case RSC_MGMT_CONVERSION_ERROR:
	case RSC_MGMT_CANCELLATION_FAILED:
		return 500; // 5.00 Internal Server Error
	case RSC_RELEASE_VERSION_NOT_SUPPORTED:
	case RSC_SPECIALIZATION_SCHEMA_NOT_FOUND:
	case RSC_NOT_IMPLEMENTED:
	case RSC_NON_BLOCKING_SYNCH_REQUEST_NOT_SUPPORTED:
		return 501; // 5.01 Not Implemented
	case RSC_TRIGGERING_DISABLED_FOR_RECIPIENT:
	case RSC_UNABLE_TO_REPLACE_GROUP_MEMBER:
	case RSC_UNABLE_TO_RECALL_REQUEST:
	case RSC_NETWORK_QOS_CONFIG_ERROR:
		return 503; // 5.03 Service Unavailable
	case RSC_REQUEST_TIMEOUT:
	case RSC_EXTERNAL_OBJECT_NOT_REACHABLE_BEFORE_RQET_TIMEOUT:
	case RSC_EXTERNAL_OBJECT_NOT_REACHABLE_BEFORE_OET_TIMEOUT:
		return 504; // 5.04 Gateway Timeout
	default:
		return 0;
	}
}

cJSON* o2pt_to_json(oneM2MPrimitive* o2pt)
{
	cJSON* json = cJSON_CreateObject();

	cJSON_AddNumberToObject(json, "rsc", o2pt->rsc);
	cJSON_AddStringToObject(json, "rqi", o2pt->rqi);
	cJSON_AddStringToObject(json, "to", o2pt->to);
	cJSON_AddStringToObject(json, "fr", o2pt->fr);
	cJSON_AddStringToObject(json, "rvi", from_rvi(o2pt->rvi));
	if (o2pt->response_pc)
		cJSON_AddItemToObject(json, "pc", cJSON_Duplicate(o2pt->response_pc, true));
	if (o2pt->cnst)
		cJSON_AddNumberToObject(json, "cnst", o2pt->cnst);
	if (o2pt->cnot)
		cJSON_AddNumberToObject(json, "cnot", o2pt->cnot);
	// if(o2pt->ty >= 0) cJSON_AddNumberToObject(json, "ty", o2pt->ty);

	return json;
}

void free_o2pt(oneM2MPrimitive* o2pt)
{
	if (o2pt->rqi)
		free(o2pt->rqi);
	if (o2pt->fr)
		free(o2pt->fr);
	if (o2pt->to)
		free(o2pt->to);
	if (o2pt->fc)
		cJSON_Delete(o2pt->fc);
	if (o2pt->fopt)
		free(o2pt->fopt);
	if (o2pt->ip)
		free(o2pt->ip);
	if (o2pt->request_pc)
		cJSON_Delete(o2pt->request_pc);
	if (o2pt->response_pc)
		cJSON_Delete(o2pt->response_pc);
	if (o2pt->mqtt_origin)
		free(o2pt->mqtt_origin);
	if (o2pt->utcmd)
		free(o2pt->utcmd);

	memset(o2pt, 0, sizeof(oneM2MPrimitive));
	free(o2pt);
	o2pt = NULL;
}

void o2ptcpy(oneM2MPrimitive** dest, oneM2MPrimitive* src)
{
	if (src == NULL)
		return;

	(*dest) = (oneM2MPrimitive*)calloc(1, sizeof(oneM2MPrimitive));

	(*dest)->fr = strdup(src->fr);
	(*dest)->to = strdup(src->to);
	if (src->rqi)
		(*dest)->rqi = strdup(src->rqi);
	if (src->request_pc)
		(*dest)->request_pc = cJSON_Duplicate(src->request_pc, true);
	if (src->fopt)
		(*dest)->fopt = strdup(src->fopt);
	if (src->ip)
		(*dest)->ip = strdup(src->ip);
	(*dest)->rvi = src->rvi;
	(*dest)->rcn = src->rcn;
	(*dest)->rcn_explicit = src->rcn_explicit;
	(*dest)->ty = src->ty;
	(*dest)->op = src->op;
	(*dest)->isFopt = src->isFopt;
	(*dest)->rsc = src->rsc;
	(*dest)->cnot = src->cnot;
	(*dest)->fc = cJSON_Duplicate(src->fc, true);
}

char* get_pi_rtnode(RTNode* rtnode)
{
	cJSON* pi = cJSON_GetObjectItem(rtnode->obj, "pi");
	if (pi)
	{
		return pi->valuestring;
	}
	else
	{
		return "";
	}
}

char* get_ri_rtnode(RTNode* rtnode)
{
	cJSON* ri = cJSON_GetObjectItem(rtnode->obj, "ri");
	if (ri)
	{
		return ri->valuestring;
	}
	else
	{
		return NULL;
	}
}

char* get_rn_rtnode(RTNode* rtnode)
{
	cJSON* rn = cJSON_GetObjectItem(rtnode->obj, "rn");
	if (rn)
	{
		return rn->valuestring;
	}
	else
	{
		return NULL;
	}
}

cJSON* get_acpi_rtnode(RTNode* rtnode)
{
	cJSON* acpi = cJSON_GetObjectItem(rtnode->obj, "acpi");
	if (acpi)
	{
		return acpi;
	}
	else
	{
		return NULL;
	}
}

char* get_ct_rtnode(RTNode* rtnode)
{
	cJSON* ct = cJSON_GetObjectItem(rtnode->obj, "ct");
	if (ct)
	{
		return ct->valuestring;
	}
	else
	{
		return NULL;
	}
}

char* get_et_rtnode(RTNode* rtnode)
{
	cJSON* et = cJSON_GetObjectItem(rtnode->obj, "et");
	if (et)
	{
		return et->valuestring;
	}
	else
	{
		return NULL;
	}
}

char* get_lt_rtnode(RTNode* rtnode)
{
	cJSON* lt = cJSON_GetObjectItem(rtnode->obj, "lt");
	if (lt)
	{
		return lt->valuestring;
	}
	else
	{
		return NULL;
	}
}

char* get_uri_rtnode(RTNode* rtnode)
{
	return rtnode->uri;
}

cJSON* getResource(cJSON* root, ResourceType ty)
{
	switch (ty)
	{
	case RT_CSE:
		return cJSON_GetObjectItem(root, "m2m:cse");
	case RT_AE:
		return cJSON_GetObjectItem(root, "m2m:ae");
	case RT_CNT:
		return cJSON_GetObjectItem(root, "m2m:cnt");
	case RT_CIN:
		return cJSON_GetObjectItem(root, "m2m:cin");
	case RT_ACP:
		return cJSON_GetObjectItem(root, "m2m:acp");
	case RT_SUB:
		return cJSON_GetObjectItem(root, "m2m:sub");
	case RT_GRP:
		return cJSON_GetObjectItem(root, "m2m:grp");
	case RT_CSR:
		return cJSON_GetObjectItem(root, "m2m:csr");
	case RT_NOD:
		return cJSON_GetObjectItem(root, "m2m:nod");
	case RT_ACPA:
		return cJSON_GetObjectItem(root, "m2m:acpA");
	case RT_AEA:
		return cJSON_GetObjectItem(root, "m2m:aeA");
	case RT_CBA:
		return cJSON_GetObjectItem(root, "m2m:cbA");
	case RT_CSRA:
		return cJSON_GetObjectItem(root, "m2m:csrA");
	case RT_CINA:
		return cJSON_GetObjectItem(root, "m2m:cinA");
	case RT_CNTA:
		return cJSON_GetObjectItem(root, "m2m:cntA");
	case RT_GRPA:
		return cJSON_GetObjectItem(root, "m2m:grpA");
	case RT_TSA:
		return cJSON_GetObjectItem(root, "m2m:tsA");
	case RT_FCNT:
	{
		cJSON *res = cJSON_GetObjectItem(root, "m2m:fcnt");
		if (!res) {
			cJSON *item = root->child;
			while (item) {
				if (item->type == cJSON_Object && item->string && strchr(item->string, ':')) {
					cJSON *cnd = cJSON_GetObjectItem(item, "cnd");
					if (cnd && cnd->type == cJSON_String) {
						return item;
					}
				}
				item = item->next;
			}
		}
		return res;
	}
	case RT_FCIN:
		return cJSON_GetObjectItem(root, "m2m:fcin");
	case RT_FCNTA:
	{
		cJSON *res = cJSON_GetObjectItem(root, "m2m:fcntA");
		if (!res)
		{
			cJSON *item = root->child;
			while (item)
			{
				size_t len = item->string ? strlen(item->string) : 0;
				if (item->type == cJSON_Object && len > 4 && strchr(item->string, ':') &&
					!strcmp(item->string + len - 4, "Annc"))
					return item;
				item = item->next;
			}
		}
		return res;
	}
	case RT_TS:
		return cJSON_GetObjectItem(root, "m2m:ts");
	case RT_TSI:
		return cJSON_GetObjectItem(root, "m2m:tsi");
	}
	return NULL;
}

int get_number_from_cjson(cJSON* json)
{
	if (!json)
		return 0;

	if (json->valueint)
		return json->valueint;
	if (json->valuestring)
		return atoi(json->valuestring);
}

cJSON* qs_to_json(char* qs)
{
	if (!qs)
		return NULL;

	cJSON* json = cJSON_CreateObject();
	if (!json)
		return NULL;

	char* qStr = strdup(qs);
	if (!qStr)
	{
		cJSON_Delete(json);
		return NULL;
	}

	char* savePtr = NULL;
	char* pair = strtok_r(qStr, "&", &savePtr);

	while (pair)
	{
		char* eq = strchr(pair, '=');

		// a parameter with no '=' or an empty key carries nothing; skip it
		if (eq && eq != pair)
		{
			*eq = '\0';
			char* key = pair;
			char* value = eq + 1;

			if (strchr(value, '+'))
			{
				// multiple values: "a+b+c" becomes ["a","b","c"]
				cJSON* arr = cJSON_CreateArray();
				char* tokPtr = NULL;
				char* ptr = strtok_r(value, "+", &tokPtr);

				while (ptr)
				{
					cJSON_AddItemToArray(arr, cJSON_CreateString(ptr));
					ptr = strtok_r(NULL, "+", &tokPtr);
				}
				cJSON_AddItemToObject(json, key, arr);
			}
			else
			{
				cJSON_AddStringToObject(json, key, value);
			}
		}
		pair = strtok_r(NULL, "&", &savePtr);
	}

	free(qStr);
	return json;
}

void filterOptionStr(FilterOperation fo, char* sql)
{
	switch (fo)
	{
	case FO_AND:
		strcat(sql, " AND ");
		break;
	case FO_OR:
		strcat(sql, " OR ");
		break;
	case FO_XOR:
		break;
	}
}

// TBD : not used
bool check_acpi_valid(oneM2MPrimitive* o2pt, cJSON* acpi)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "check_acpi_valid");
	bool ret = true;

	int acpi_size = cJSON_GetArraySize(acpi);

	for (int i = 0; i < acpi_size; i++)
	{
		char* acp_uri = cJSON_GetArrayItem(acpi, i)->valuestring;
		RTNode* acp_rtnode = find_rtnode(acp_uri);
		if (!acp_rtnode)
		{
			ret = false;
			handle_error(o2pt, RSC_NOT_FOUND, "resource `acp` does not found");
			break;
		}
		else
		{
			if ((get_acop_origin(o2pt, o2pt->fr, acp_rtnode, 1) & ACOP_UPDATE) != ACOP_UPDATE)
			{
				ret = false;
				handle_error(o2pt, RSC_ORIGINATOR_HAS_NO_PRIVILEGE, "originator has no privilege");
				break;
			}
		}
	}

	return ret;
}

/**
 * @brief get the list of acps that originator has no discovery privilege
 * @param o2pt oneM2MPrimitive
 * @param rtnode target resource node
 * @return list of acps
 * @note for Thread-Safe behavior, lock mutex outside initial call as the function is recursive.
 */
cJSON* getNonDiscoverableAcp(oneM2MPrimitive* o2pt, RTNode* rtnode)
{
	cJSON* acp_list = cJSON_CreateArray();
	while (rtnode)
	{
		if (rtnode->ty == RT_ACP)
		{
			if ((get_acop_origin(o2pt, o2pt->fr, rtnode, 0) & ACOP_DISCOVERY) != ACOP_DISCOVERY)
			{
				cJSON_AddItemToArray(acp_list, cJSON_CreateString(get_uri_rtnode(rtnode)));
			}
		}
		if (rtnode->child)
		{
			cJSON* pjson = NULL;
			cJSON* child_acp_list = getNonDiscoverableAcp(o2pt, rtnode->child);
			cJSON_ArrayForEach(pjson, child_acp_list)
			{
				cJSON_AddItemToArray(acp_list, cJSON_CreateString(pjson->valuestring));
			}
			cJSON_Delete(child_acp_list);
		}
		rtnode = rtnode->sibling_right;
	}
	return acp_list;
}

cJSON* getNoPermAcopDiscovery(oneM2MPrimitive* o2pt, RTNode* rtnode, ACOP acop)
{
	cJSON* acp_list = cJSON_CreateArray();

	while (rtnode)
	{
		if (rtnode->ty == RT_ACP)
		{
			if ((get_acop_origin(o2pt, o2pt->fr, rtnode, 0) & acop) != acop)
			{
				cJSON_AddItemToArray(acp_list, cJSON_CreateString(get_uri_rtnode(rtnode)));
			}
		}
		if (rtnode->child)
		{
			cJSON* pjson = NULL;
			cJSON* child_acp_list = getNoPermAcopDiscovery(o2pt, rtnode->child, acop);
			cJSON_ArrayForEach(pjson, child_acp_list)
			{
				cJSON_AddItemToArray(acp_list, cJSON_CreateString(pjson->valuestring));
			}
			cJSON_Delete(child_acp_list);
		}
		rtnode = rtnode->sibling_right;
	}

	return acp_list;
}

int requestToResource(oneM2MPrimitive* o2pt, RTNode* rtnode)
{

	cJSON* pjson = NULL;
	char* ptr = NULL;
	int rsc = 0;
	if (!rtnode)
		return RSC_NOT_FOUND;
	logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource [%s]", get_uri_rtnode(rtnode));
	char *pc_dbg = cJSON_PrintUnformatted(o2pt->request_pc);
	logger("UTIL", LOG_LEVEL_DEBUG, "o2pt->request_pc [%s]", pc_dbg ? pc_dbg : "(null)");
	free(pc_dbg);
	// TS-0001 9.6.8: a Resource-ID notification target may be an AE or a CSE;
	// the Hosting CSE uses the target's poa/rr to deliver the notification
	if (rtnode->ty == RT_AE || rtnode->ty == RT_CSR)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource AE [%s]", rtnode->rn);
		cJSON* ae = rtnode->obj;
		cJSON* poa = cJSON_GetObjectItem(ae, "poa");
		cJSON* rr = cJSON_GetObjectItem(ae, "rr");

		if (!rr || rr->type == cJSON_False)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource AE [%s] rr is false", rtnode->rn);
			return RSC_TARGET_NOT_REACHABLE;
		}
		if (!poa)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource AE [%s] poa is NULL", rtnode->rn);
			return RSC_BAD_REQUEST;
		}
		Protocol prot;
		HTTPRequest* req = NULL;
		HTTPResponse* res = NULL;
		char* host, * path;
		int port;

		cJSON_ArrayForEach(pjson, poa)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "pjson->valuestring [%s]", pjson->valuestring);
			if(strcmp(pjson->valuestring, "ws://default") == 0 ||strcmp(pjson->valuestring, "ws://") == 0 || strcmp(pjson->valuestring, "ws") == 0 ){
#ifdef ENABLE_WS
				websocket_check_and_forwarding_from_sessionTable(o2pt, rtnode);
#endif
				break;
			}


			if (parsePoa(pjson->valuestring, &prot, &host, &port, &path) == -1)
			{
				logger("UTIL", LOG_LEVEL_DEBUG, "poa parse error %d", 0);
				continue;
			}
			switch (prot)
			{
				case PROT_HTTP:
				case PROT_HTTPS:
					logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource HTTP [%s]", pjson->valuestring);
					req = (HTTPRequest*)calloc(1, sizeof(HTTPRequest));
					res = (HTTPResponse*)calloc(1, sizeof(HTTPResponse));
					req->method = op_to_method(o2pt->op);
					req->uri = strdup(path);
					req->payload = strdup(cJSON_PrintUnformatted(o2pt->request_pc));
					req->payload_size = strlen(req->payload);
					req->qs = NULL;
					req->headers = calloc(1, sizeof(header_t));
					add_header("X-M2M-Origin", o2pt->fr, req->headers);
					add_header("X-M2M-RI", o2pt->rqi, req->headers);
					add_header("Content-Type", "application/json", req->headers);
					add_header("X-M2M-RVI", from_rvi(o2pt->rvi), req->headers);


					if (prot == PROT_HTTPS)
						send_https_request(host, port, req, res);
					else
						send_http_request(host, port, req, res);
					ptr = search_header(res->headers, "x-m2m-rsc");
					if (ptr)
					{
						rsc = atoi(ptr);
						logger("UTIL", LOG_LEVEL_DEBUG, "requestToresource RSC %d", rsc);
					}
					else
					{
						rsc = RSC_BAD_REQUEST;
					}
					free_HTTPResponse(res);
					free_HTTPRequest(req);

					
					break;
				case PROT_MQTT:
	#ifdef ENABLE_MQTT // TODO
					// mqtt_request(o2pt, host, port, path);
	#endif
					break;
					case PROT_WS:
	#ifdef ENABLE_WS // TODO
					
					// mqtt_request(o2pt, host, port, path);
					NotiTarget* nt = calloc(1, sizeof(NotiTarget));
					o2pt->to = strdup(path);
					strncpy(nt->host, host, 1024);
					nt->port = port;
					nt->noti_json = strdup(cJSON_PrintUnformatted(o2pt->request_pc));
					logger("WEBSOCKET", LOG_LEVEL_DEBUG, "WS SUB DEBUG CHECK IS IT?");
					logger("UTIL", LOG_LEVEL_DEBUG, "nt->noti_json [%s]", nt->noti_json);
					rsc = ws_protocol_binding_notify(o2pt, nt);
					free(nt->noti_json);
					free(nt);

	#endif
					break;

			}
			if (host)
				free(host);
			if (path)
				free(path);
		}
	}

	return rsc;
}

char *make_subscription_reference(const char *ri)
{
	if (!ri) return NULL;
	size_t n = strlen(ri) + strlen(CSE_BASE_RI) + 3;
	char *sur = (char *)malloc(n);
	if (!sur) return NULL;
	snprintf(sur, n, "/%s/%s", CSE_BASE_RI, ri);
	return sur;
}

int send_verification_request(char* to, char* noti_uri, cJSON* noti_cjson)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "send_verification_request");
	oneM2MPrimitive* o2pt = calloc(1, sizeof(oneM2MPrimitive));
	NotiTarget* nt;
	RTNode* rtnode = NULL;
	int rsc = 0;

	o2pt->op = OP_NOTIFY;
	o2pt->fr = strdup("/" CSE_BASE_RI);
	o2pt->rvi = CSE_RVI;
	o2pt->rqi = strdup("notify");
	o2pt->request_pc = cJSON_Duplicate(noti_cjson, true);

	ResourceAddressingType rat = checkResourceAddressingType(noti_uri);

	if (rat == CSE_RELATIVE)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "CSE_RELATIVE");
		o2pt->to = strdup(noti_uri);
		rtnode = find_rtnode(noti_uri);
		if (!rtnode)
		{
			free_o2pt(o2pt);
			return RSC_NOT_FOUND;
		}
		rsc = requestToResource(o2pt, rtnode);
		logger("UTIL", LOG_LEVEL_DEBUG, "requestToResource result value: %d", rsc);
	}
	else if (rat == SP_RELATIVE)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "SP_RELATIVE");
		o2pt->to = strdup(noti_uri);

		forwarding_onem2m_resource(o2pt, find_csr_rtnode_by_uri(noti_uri));
		rsc = o2pt->rsc;
	}
	else if (rat == PROTOCOL_BINDING)
	{
		

		logger("UTIL", LOG_LEVEL_DEBUG, "protocol binding");
		Protocol prot;
		char* host, * path;
		int port;
		nt = calloc(1, sizeof(NotiTarget));

		printf("noti_uri : %s\n", noti_uri);
		if(strcmp(noti_uri, "ws://default") == 0 ||strcmp(noti_uri, "ws://") == 0 || strcmp(noti_uri, "ws") == 0 ){
			o2pt->to = strdup(to);
#ifdef ENABLE_WS
			websocket_check_and_forwarding_from_sessionTable(o2pt, rtnode);
#endif
			return 2000;
		}

		if (parsePoa(noti_uri, &prot, &host, &port, &path) == -1)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "poa parse error");
			free(nt);
			return RSC_BAD_REQUEST;
		}
		o2pt->to = strdup(to);
		strncpy(nt->host, host, 1024);
		nt->port = port;
		nt->noti_json = cJSON_PrintUnformatted(noti_cjson);
		snprintf(nt->target, sizeof(nt->target), "%s", path);
		nt->prot = prot;

		switch (prot)
		{
		case PROT_HTTP:
		case PROT_HTTPS:
			rsc = http_notify(o2pt, host, port, nt);
			break;
		case PROT_MQTT:
#ifdef ENABLE_MQTT
		rsc = mqtt_notify(o2pt, noti_cjson, nt);	
#endif
			break;
#ifdef ENABLE_COAP
		case PROT_COAP:
			coap_notify(o2pt, noti_cjson, nt);
#endif
			break;
		case PROT_WS:
		// logger("UTIL", LOG_LEVEL_DEBUG, "1111");
#ifdef ENABLE_WS
			rsc = ws_protocol_binding_notify(o2pt, nt);
#endif
			printf("rsc : %d\n", rsc);
			break;
		}

		free(nt->noti_json);
		free(nt);
		if (host)
			free(host);
		if (path)
			free(path);
	}

	// o2pt->fr = NULL;
	free_o2pt(o2pt);
	return rsc;
}

int notify_to_nu(RTNode* sub_rtnode, cJSON* noti_cjson, int net)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "notify_to_nu");
	cJSON* sub = sub_rtnode->obj;
	int uri_len = 0, index = 0;
	char* noti_json = NULL;
	char* p = NULL;
	char port[10] = { '\0' };
	bool isNoti = false;
	NotiTarget* nt = NULL;
	cJSON* pjson = NULL;
	RTNode* rtnode = NULL;

	int rsc = 0;
	cJSON* nu = cJSON_GetObjectItem(sub, "nu");
	if (!nu)
		return RSC_OK;

	oneM2MPrimitive* o2pt = calloc(1, sizeof(oneM2MPrimitive));
	o2pt->op = OP_NOTIFY;
	o2pt->to = strdup("/");
	o2pt->fr = strdup("/" CSE_BASE_RI);
	o2pt->rvi = CSE_RVI;
	o2pt->rqi = strdup("notify");
	o2pt->request_pc = cJSON_Duplicate(noti_cjson, true);

	cJSON_ArrayForEach(pjson, nu)
	{
		char* noti_uri = strdup(pjson->valuestring);
		logger("UTIL", LOG_LEVEL_DEBUG, "noti_uri : %s", noti_uri);
		index = 0;


		if(strcmp(pjson->valuestring, "ws://default") == 0 ||strcmp(pjson->valuestring, "ws://") == 0 || strcmp(pjson->valuestring, "ws") == 0 ){
#ifdef ENABLE_WS
			websocket_check_and_forwarding_from_sessionTable(o2pt, rtnode);
#endif
			break;
		}

		ResourceAddressingType rat = checkResourceAddressingType(noti_uri);

		if (rat == CSE_RELATIVE)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "CSE_RELATIVE");
			cJSON_DeleteItemFromObject(o2pt->request_pc, "vrq");
			rtnode = find_rtnode(noti_uri);
			if (!rtnode) {
				logger("UTIL", LOG_LEVEL_ERROR, "CSE_RELATIVE: find_rtnode(%s) failed", noti_uri);
				free(noti_uri);
				continue;
			}
			rsc = requestToResource(o2pt, rtnode);
			if (rsc != RSC_OK) {
				logger("UTIL", LOG_LEVEL_ERROR, "CSE_RELATIVE: requestToResource failed (%d)", rsc);
				free(noti_uri);
				continue;
			}
		}
		else if (rat == SP_RELATIVE)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "SP_RELATIVE");
			oneM2MPrimitive noti_o2pt;
			memset(&noti_o2pt, 0, sizeof(oneM2MPrimitive));
			noti_o2pt.op = OP_NOTIFY;
			noti_o2pt.fr = strdup("/" CSE_BASE_RI);
			noti_o2pt.to = strdup(noti_uri);
			noti_o2pt.rqi = strdup("notify");
			noti_o2pt.rvi = CSE_RVI;
			noti_o2pt.request_pc = cJSON_Duplicate(noti_cjson, true);

			forwarding_onem2m_resource(&noti_o2pt, find_csr_rtnode_by_uri(noti_uri));
			// rtnode = get_remote_resource(noti_uri, &rsc);
			// if (rtnode)
			// {
			// 	rsc = requestToResource(o2pt, rtnode);
			// 	free_rtnode(rtnode);
			// 	rtnode = NULL;
			// }
			// else
			// {
			// 	logger("UTIL", LOG_LEVEL_DEBUG, "SP_RELATIVE resource not found");
			// }
		}
		else if (rat == PROTOCOL_BINDING)
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "protocol binding %s", noti_cjson->valuestring);
			Protocol prot;
			char* host, * path;
			int port;
			nt = calloc(1, sizeof(NotiTarget));

			if (parsePoa(noti_uri, &prot, &host, &port, &path) == -1)
			{
				logger("UTIL", LOG_LEVEL_DEBUG, "poa parse error");
				free(noti_uri);
				continue;
			}
			o2pt->to = strdup(path);
			strncpy(nt->host, host, 1024);
			nt->port = port;
			nt->noti_json = cJSON_PrintUnformatted(noti_cjson);
			snprintf(nt->target, sizeof(nt->target), "%s", path);
			nt->prot = prot;
			switch (prot)
			{
			case PROT_HTTP:
			case PROT_HTTPS:
				rsc = http_notify(o2pt, host, port, nt);
				break;
#ifdef ENABLE_MQTT
			case PROT_MQTT:
				rsc = mqtt_notify(o2pt, noti_cjson, nt);
				break;
#endif
#ifdef ENABLE_COAP
			case PROT_COAP:
				coap_notify(o2pt, noti_json, nt);
				break;
#endif
#ifdef ENABLE_WS
			case PROT_WS:
				rsc = ws_protocol_binding_notify(o2pt, nt);
				break;
#endif
			}
			free(nt->noti_json);
			free(nt);
			if (host)
				free(host);
			if (path)
				free(path);
		}
		free(noti_uri);
	}

	free_o2pt(o2pt);
	return RSC_OK;
}

/**
 * @brief Content for rcn=modifiedAttributes: the attributes of `after` that the
 *        CSE assigned or changed relative to `before`, minus those whose value is
 *        exactly what the request provided. Attributes removed by the CSE are
 *        reported as null.
 * @param before CREATE: the request content; UPDATE: the resource before the update
 * @param after  the resource as stored
 * @param req    the request content
 * @return new object (caller owns)
 */
cJSON* modified_attributes(cJSON* before, cJSON* after, cJSON* req)
{
	cJSON* res = cJSON_CreateObject();
	cJSON* v = NULL;
	cJSON_ArrayForEach(v, after)
	{
		cJSON* old = cJSON_GetObjectItem(before, v->string);
		cJSON* asked = cJSON_GetObjectItem(req, v->string);
		if ((old && cJSON_Compare(v, old, true)) || (asked && cJSON_Compare(v, asked, true)))
			continue;
		cJSON_AddItemToObject(res, v->string, cJSON_Duplicate(v, true));
	}
	cJSON_ArrayForEach(v, before)
	{
		if (cJSON_GetObjectItem(after, v->string))
			continue;
		cJSON* asked = cJSON_GetObjectItem(req, v->string);
		if (asked && cJSON_IsNull(asked))
			continue;	// removal was what the request asked for
		cJSON_AddItemToObject(res, v->string, cJSON_CreateNull());
	}
	return res;
}

void update_resource(cJSON* old_obj, cJSON* new_obj)
{
	cJSON* pjson = new_obj->child;
	while (pjson)
	{
		if (cJSON_GetObjectItem(old_obj, pjson->string))
		{
			if (pjson->type == cJSON_NULL)
			{
				cJSON_DeleteItemFromObject(old_obj, pjson->string);
			}
			else
			{
				cJSON_ReplaceItemInObject(old_obj, pjson->string, cJSON_Duplicate(pjson, 1));
			}
		}
		else if (pjson->type != cJSON_NULL)
		{
			// `attr: null` for an attribute that isn't present is a no-op delete,
			// not "store a null" (which would then surface in the response).
			cJSON_AddItemToObject(old_obj, pjson->string, cJSON_Duplicate(pjson, 1));
		}
		pjson = pjson->next;
	}
}

/**
 * @brief validate sub attribute
 * @param obj attribute supported
 * @param attr attribute to validate
 * @param err_msg error message
 * @return true if valid, false if invalid
 * */
bool validate_sub_attr(cJSON* obj, cJSON* attr, char* err_msg)
{
	if (!attr)
		return false;
	if (!obj)
		return false;
	cJSON* verifier = NULL;
	cJSON* verifiee = NULL;

	verifier = cJSON_GetObjectItem(obj, attr->string);
	if (!verifier && obj->type == cJSON_Array)
	{
		verifier = obj;
	}

	if (!verifier)
	{
		if (err_msg)
		{
			sprintf(err_msg, "invalid attribute : %s", attr->string);
		}
		return false;
	}
	if (attr->type != cJSON_NULL && verifier->type != attr->type)
	{ // if attribute type is null it is deleting attribute(on update)
		if (verifier->type == cJSON_True || verifier->type == cJSON_False)
		{
			if (attr->type == cJSON_True || attr->type == cJSON_False)
			{
			}
			else
			{
				if (err_msg)
				{
					sprintf(err_msg, "invalid attribute type : %s", attr->string);
				}
				return false;
			}
		}
		else
		{
			if (err_msg)
			{
				sprintf(err_msg, "invalid attribute type : %s", attr->string);
			}
			return false;
		}
	}
	if (attr->type == cJSON_Object)
	{
		cJSON_ArrayForEach(verifiee, attr)
		{
			if (cJSON_GetArraySize(verifiee) > 0)
			{
				if (!validate_sub_attr(verifier, verifiee, err_msg))
				{
					return false;
				}
			}
		}
	}
	else if (attr->type == cJSON_Array)
	{
		cJSON_ArrayForEach(verifiee, attr)
		{
			if (verifiee->type != verifier->child->type)
			{
				if (err_msg)
				{
					sprintf(err_msg, "invalid attribute type : %s", attr->string);
				}
				return false;
			}
			if (verifiee->type == cJSON_Object)
			{
				cJSON* verifiee_child = NULL;
				cJSON_ArrayForEach(verifiee_child, verifiee)
				{
					if (!validate_sub_attr(verifier->child, verifiee_child, err_msg))
					{
						return false;
					}
				}
			}
		}
	}

	return true;
}

/**
 * @brief validate requested attribute
 * @param obj attribute received
 * @param ty resource type
 * @param err_msg buffer for error message
 * @return true if valid, false if invalid
 */
bool is_attr_valid(cJSON* obj, ResourceType ty, char* err_msg)
{
	extern cJSON* ATTRIBUTES;
	cJSON* attrs = NULL;
	cJSON* general_attrs = NULL;
	bool flag = false;
	attrs = cJSON_GetObjectItem(ATTRIBUTES, get_resource_key(ty));
	general_attrs = cJSON_GetObjectItem(ATTRIBUTES, "general");
	if (!attrs)
		return false;
	if (!general_attrs)
		return false;
	if (!cJSON_IsObject(attrs))
		return false;

	cJSON* pjson = cJSON_GetObjectItem(obj, get_resource_key(ty));
	cJSON* attr = NULL;
	if (!pjson)
		return false;
	pjson = pjson->child;
	while (pjson)
	{
		if (validate_sub_attr(attrs, pjson, err_msg))
		{
			flag = true;
		}
		if (flag)
		{
			pjson = pjson->next;
			flag = false;
			continue;
		}
		if (validate_sub_attr(general_attrs, pjson, err_msg))
		{
			flag = true;
		}
		if (!flag)
		{
			return false;
		}
		pjson = pjson->next;
		flag = false;
	}

	return true;
}

// create-mandatory (M) attribute short-names for `ty`, NULL-terminated (or NULL)
static const char *const *get_create_m_fields(ResourceType ty) {
	for (int i = 0; M_TABLE[i].ty != RT_MIXED; i++) {
		if (M_TABLE[i].ty == ty) return M_TABLE[i].m;
	}
	return NULL;
}

// create-optional (O) attribute short-names for `ty`, NULL-terminated (or NULL)
static const char *const *get_create_o_fields(ResourceType ty) {
	for (int i = 0; M_TABLE[i].ty != RT_MIXED; i++) {
		if (M_TABLE[i].ty == ty) return M_TABLE[i].o;
	}
	return NULL;
}

int validate_mandatory_attrs(ResourceType ty, cJSON *obj, Operation op, char **error_msg)
{
	const char *const *ma_fields = get_create_m_fields(ty);
	if (!ma_fields || !obj) return RSC_OK;

	for (int i = 0; ma_fields[i] != NULL; i++) {
		cJSON *item = cJSON_GetObjectItem(obj, ma_fields[i]);

		if (op == OP_CREATE) {
			if (!item || cJSON_IsNull(item)) {
				if (error_msg) *error_msg = "insufficient mandatory attribute(s)";
				return RSC_BAD_REQUEST;
			}
		} else if (op == OP_UPDATE) {
			if (item && cJSON_IsNull(item)) {
				if (error_msg) *error_msg = "mandatory attribute cannot be null";
				return RSC_BAD_REQUEST;
			}
		}
	}
	return RSC_OK;
}

/**
 * Get Request Primitive and acpi attribute and validate it.
 * @param o2pt oneM2M request primitive
 * @param acpiAttr acpi attribute cJSON object
 * @param op operation that carries the attribute
 * @return RSC_OK if valid, otherwise an oneM2M error code
 */
int validate_acpi(oneM2MPrimitive* o2pt, cJSON* acpiAttr, Operation op)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "validate_acpi %d", op);
	/* Authorization is performed against the target resource before this structural check. */
	if (!acpiAttr)
	{
		return RSC_OK;
	}
	if (cJSON_IsNull(acpiAttr))
	{
		if (op == OP_UPDATE)
		{
			return RSC_OK;
		}
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` is null");
	}
	if (!cJSON_IsArray(acpiAttr))
	{
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` is in invalid form");
	}
	if (cJSON_GetArraySize(acpiAttr) == 0)
	{
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` is empty");
	}

	cJSON* acpi = NULL;
	cJSON_ArrayForEach(acpi, acpiAttr)
	{
		if (!cJSON_IsString(acpi) || !acpi->valuestring || is_blank_string(acpi->valuestring))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` contains an invalid resource identifier");
		}

		bool is_remote = false;
		RTNode* acp = resolve_acpi(acpi->valuestring, &is_remote);
		if (!acp)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "resource `acp` is not found");
		}
		ResourceType acp_ty = acp->ty;
		if (is_remote)
			free_rtnode(acp);
		if (acp_ty != RT_ACP)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` does not reference an accessControlPolicy resource");
		}
	}

	return RSC_OK;
}

/**
 * @brief validate acr attribute especially acip
 * @param o2pt oneM2M request primitive
 * @param acr_attr acr attribute cJSON object
 * @return RSC_OK if valid, else if invalid
 */
int validate_acr(oneM2MPrimitive* o2pt, cJSON* acr_attr)
{
	cJSON* acr = NULL;
	cJSON* acop = NULL;
	cJSON* acor = NULL;
	cJSON* acco = NULL;
	cJSON* acip = NULL;
	cJSON* ipv4 = NULL;
	char* ptr = NULL;

	int mask = 0;

	if (!acr_attr || !cJSON_IsArray(acr_attr))
	{
		return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acr` is in invalid form");
	}

	cJSON_ArrayForEach(acr, acr_attr)
	{
		if (!cJSON_IsObject(acr))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acr` is in invalid form");
		}

		acor = cJSON_GetObjectItem(acr, "acor");
		if (!acor || !cJSON_IsArray(acor) || cJSON_GetArraySize(acor) == 0)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acor` is invalid");
		}

		acop = cJSON_GetObjectItem(acr, "acop");
		if (!acop || !cJSON_IsNumber(acop) || acop->valueint > 63 || acop->valueint < 0)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acop` is invalid");
		}
		acco = cJSON_GetObjectItem(acr, "acco");

		if (acco)
		{
			if ((acip = cJSON_GetObjectItem(acco, "acip")))
			{
				cJSON_ArrayForEach(ipv4, cJSON_GetObjectItem(acip, "ipv4"))
				{
					ptr = NULL;
					if (!cJSON_IsString(ipv4))
					{
						return handle_error(o2pt, RSC_BAD_REQUEST, "ip in attribute `acip` is invalid");
					}
					if ((ptr = strchr(ipv4->valuestring, '/')))
					{
						mask = atoi(ptr + 1);
						if (mask > 32 || mask < 0)
						{
							return handle_error(o2pt, RSC_BAD_REQUEST, "ip in attribute `acip` is invalid");
						}
						*ptr = '\0';
					}
					struct sockaddr_in sa;
					if (inet_pton(AF_INET, ipv4->valuestring, &(sa.sin_addr)) != 1)
					{
						if (ptr)
							*ptr = '/';
						return handle_error(o2pt, RSC_BAD_REQUEST, "ip in attribute `acip` is invalid");
					}
					if (ptr)
						*ptr = '/';
				}
			}
		}
	}

	return RSC_OK;
}

/**
 * @brief check if the expiration time is valid
 * @param et expiration time
 * @return true if valid, false if invalid
 */
bool isETvalid(char* et)
{
	if (!et) return false;
	char* now = get_local_time(0);
	if (strcmp(et, now) < 0)
	{
		free(now);
		return false;
	}
	free(now);
	return true;
}

int register_remote_cse()
{
	char buf[1024];
	HTTPRequest* req = (HTTPRequest*)calloc(sizeof(HTTPRequest), 1);
	HTTPResponse* res = (HTTPResponse*)calloc(sizeof(HTTPResponse), 1);
	int status_code = 0;
	sprintf(buf, "/%s/%s", REMOTE_CSE_NAME, CSE_BASE_RI);

	req->method = "GET";
	req->uri = strdup(buf);
	req->qs = NULL;
	req->prot = strdup("HTTP/1.1");
	req->payload = NULL;
	req->payload_size = 0;
	req->headers = calloc(sizeof(header_t), 1);
	add_header("X-M2M-Origin", "/" CSE_BASE_RI, req->headers);
	add_header("X-M2M-RI", "check-cse-registered", req->headers);
	add_header("Accept", "application/json", req->headers);
	// add_header("Content-Type", "application/json", req->headers);
	add_header("X-M2M-RVI", from_rvi(CSE_RVI), req->headers);

	send_http_request(REMOTE_CSE_HOST, REMOTE_CSE_PORT, req, res);
	logger("UTIL", LOG_LEVEL_DEBUG, "Remote CSE registration check: %d", res->status_code);
	status_code = res->status_code;

	if (status_code == 999 || status_code == 500)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "Remote CSE is not running");
		free_HTTPRequest(req);
		free_HTTPResponse(res);
		return status_code;
	}

	if (res->status_code != 200)
	{
		free_HTTPRequest(req);
		free_HTTPResponse(res);
		logger("UTIL", LOG_LEVEL_DEBUG, "Remote CSE is not registered");
		req = (HTTPRequest*)calloc(sizeof(HTTPRequest), 1);
		res = (HTTPResponse*)calloc(sizeof(HTTPResponse), 1);
		// register MN-CSE
		req->method = "POST";
		sprintf(buf, "/%s", REMOTE_CSE_NAME);
		req->uri = strdup(buf);
		req->qs = NULL;
		req->prot = strdup("HTTP/1.1");

		req->headers = calloc(sizeof(header_t), 1);
		add_header("X-M2M-Origin", "/" CSE_BASE_RI, req->headers);
		add_header("X-M2M-RI", "register-cse", req->headers);
		add_header("Accept", "application/json", req->headers);
		add_header("Content-Type", "application/json;ty=16", req->headers);
		add_header("X-M2M-RVI", from_rvi(CSE_RVI), req->headers);

		cJSON* root = cJSON_CreateObject();
		cJSON* csr = cJSON_Duplicate(rt->cb->obj, 1);
		init_csr(csr);
		cJSON_AddItemToObject(root, get_resource_key(RT_CSR), csr);
		req->payload = cJSON_PrintUnformatted(root);
		cJSON_Delete(root);

		req->payload_size = strlen(req->payload);
		send_http_request(REMOTE_CSE_HOST, REMOTE_CSE_PORT, req, res);
		logger("UTIL", LOG_LEVEL_DEBUG, "Remote CSE registration: %d", res->status_code);
		logger("UTIL", LOG_LEVEL_DEBUG, "Remote CSE registration: %s", res->payload);
		char* rsc = 0;
		if ((rsc = search_header(res->headers, "x-m2m-rsc")))
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "Remote CSE registration: %s", rsc);
			if (atoi(rsc) != RSC_CREATED)
			{
				logger("UTIL", LOG_LEVEL_ERROR, "Remote CSE registration failed");
				free_HTTPRequest(req);
				free_HTTPResponse(res);
				return atoi(rsc);
			}
		}
		else
		{
			logger("UTIL", LOG_LEVEL_ERROR, "Remote CSE registration failed");
			free_HTTPRequest(req);
			free_HTTPResponse(res);
			return -1;
		}
	}

	free_HTTPRequest(req);
	free_HTTPResponse(res);

	return 0;
}

int create_local_csr()
{
	char buf[256] = { 0 };
	char *cse_ri = strchr(REMOTE_CSE_ID, '/');
	if (cse_ri) cse_ri++;
	else cse_ri = REMOTE_CSE_ID;
	
	snprintf(buf, sizeof(buf), "%s/%s", CSE_BASE_NAME, cse_ri);
	RTNode* existing_csr = find_rtnode(buf);
	if (existing_csr) {
		// On restart the registrar CSR is restored from DB by init_resource_tree(),
		// which does not populate rt->registrar_csr. Set it here so the upstream
		// routing fallback (find_csr_rtnode_by_uri) and update_remote_csr_dcse()
		// keep working after a restart.
		logger("MAIN", LOG_LEVEL_DEBUG, "Local CSR already exists");
		rt->registrar_csr = existing_csr;
		return 0;
	};
	
	HTTPRequest* req = (HTTPRequest*)calloc(1, sizeof(HTTPRequest));
	HTTPResponse* res = (HTTPResponse*)calloc(1, sizeof(HTTPResponse));
	
	req->method = "GET";
	req->uri = strdup("/" REMOTE_CSE_NAME);
	req->qs = NULL;
	req->prot = strdup("HTTP/1.1");
	req->payload = NULL;
	req->payload_size = 0;
	req->headers = calloc(sizeof(header_t), 1);
	add_header("X-M2M-Origin", "/" CSE_BASE_RI, req->headers);
	add_header("X-M2M-RI", "retrieve-cb", req->headers);
	add_header("Accept", "application/json", req->headers);
	// add_header("Content-Type", "application/json", req->headers);
	add_header("X-M2M-RVI", from_rvi(CSE_RVI), req->headers);
	
	send_http_request(REMOTE_CSE_HOST, REMOTE_CSE_PORT, req, res);
	
	if (res->status_code == 404)
	{
		logger("MAIN", LOG_LEVEL_ERROR, "Remote CSE is not online : %d", res->status_code);
		free_HTTPRequest(req);
		free_HTTPResponse(res);
		return res->status_code;
	}
	
	cJSON* csr = cJSON_CreateObject();
	add_general_attribute(csr, rt->cb, RT_CSR);
	
	cJSON_DeleteItemFromObject(csr, "rn");
	snprintf(buf, sizeof(buf), "/%s", cse_ri);
	cJSON_AddItemToObject(csr, "csi", cJSON_CreateString(buf));
	snprintf(buf, sizeof(buf), "/%s/%s", cse_ri, REMOTE_CSE_NAME);
	cJSON_AddItemToObject(csr, "cb", cJSON_CreateString(buf));
	cJSON_AddItemToObject(csr, "rn", cJSON_CreateString(cse_ri));
	cJSON *poa = cJSON_CreateArray();
	char buffer[128] = { 0 };
	snprintf(buffer, 128, "http://%s:%d", REMOTE_CSE_HOST, REMOTE_CSE_PORT);
	cJSON_AddItemToArray(poa, cJSON_CreateString(buffer));
	// ToDo: add mqtt, ws, coap poa
	cJSON_AddItemToObject(csr, "poa", poa);
	
	cJSON* root = cJSON_Parse(res->payload);
	cJSON* remote_cb = cJSON_GetObjectItem(root, get_resource_key(RT_CSE));
	if (remote_cb)
	{
		cJSON* pjson = NULL;
		if ((pjson = cJSON_GetObjectItem(remote_cb, "cst")))
		{
			cJSON_AddItemToObject(csr, "cst", cJSON_Duplicate(pjson, 1));
		}
		// if(pjson = cJSON_GetObjectItem(remote_cb, "rn")){
			// }
		if ((pjson = cJSON_GetObjectItem(remote_cb, "dcse")))
		{
			cJSON_AddItemToObject(csr, "dcse", cJSON_Duplicate(pjson, 1));
		}
		if ((pjson = cJSON_GetObjectItem(remote_cb, "poa")))
		{
			cJSON_ReplaceItemInObject(csr, "poa", cJSON_Duplicate(pjson, 1));
		}
		if ((pjson = cJSON_GetObjectItem(remote_cb, "rr")))
		{
			cJSON_AddItemToObject(csr, "rr", cJSON_Duplicate(pjson, 1));
		}
		if ((pjson = cJSON_GetObjectItem(remote_cb, "srv")))
		{
			cJSON_AddItemToObject(csr, "srv", cJSON_Duplicate(pjson, 1));
		}
	} else {
		logger("MAIN", LOG_LEVEL_ERROR, "Remote CSE not valid");
	}
		
	cJSON_Delete(root);
		
	// int rsc = validate_csr(o2pt, parent_rtnode, csr, OP_CREATE);
	// if(rsc != RSC_OK){
	// 	cJSON_Delete(root);
	// 	return rsc;
	// }

	char* ptr = malloc(1024);
	sprintf(ptr, "%s/%s", CSE_BASE_NAME, cse_ri);
	cJSON_AddItemToObject(csr, "uri", cJSON_CreateString(ptr));
	int result = db_store_resource(csr, ptr);
	if (result == -1)
	{
		cJSON_Delete(csr);
		free(ptr);
		ptr = NULL;
		free_HTTPRequest(req);
		free_HTTPResponse(res);
		return RSC_INTERNAL_SERVER_ERROR;
	}
	free(ptr);
	ptr = NULL;

	RTNode* rtnode = create_rtnode(csr, RT_CSR);
	add_child_resource_tree(rt->cb, rtnode);

	rt->registrar_csr = rtnode;

	free_HTTPRequest(req);
	free_HTTPResponse(res);
	return 0;
}

int deRegister_csr()
{
	RTNode* rtnode = rt->cb->child;
	RTNode* next_rt = NULL;
	Protocol prot = PROT_HTTP;
	char* path = NULL;
	char* host = NULL;
	int port = 0;

	while (rtnode)
	{
		next_rt = rtnode->sibling_right;
		if (rtnode->ty == RT_CSR)
		{
			char buf[1024] = { 0 };
			cJSON* csr = rtnode->obj;
			cJSON* csi = cJSON_GetObjectItem(csr, "csi");
			cJSON* cb = cJSON_GetObjectItem(csr, "cb");

			cJSON* poa = cJSON_GetObjectItem(csr, "poa");
			cJSON* pjson = NULL;
			oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(sizeof(oneM2MPrimitive), 1);
			o2pt->op = OP_DELETE;
			o2pt->fr = strdup("/" CSE_BASE_RI);
			sprintf(buf, "%s/%s", csi->valuestring, CSE_BASE_RI);
			o2pt->to = strdup(buf);
			o2pt->rqi = strdup("delete-csr");
			o2pt->rvi = CSE_RVI;

			forwarding_onem2m_resource(o2pt, rtnode);
			free_o2pt(o2pt);

			db_delete_onem2m_resource(rtnode);
		}

		rtnode = next_rt;
	}
	return 0;
}

/**
 * @brief update dcse of remote cse in registrar csr
 * @return 0 if success, -1 if failed
 */
int update_remote_csr_dcse()
{
	RTNode* rtnode = rt->registrar_csr;
	if (!rtnode)
	{
		return 0;
	}
	cJSON* root = NULL;
	cJSON* dcse = cJSON_GetObjectItem(rt->cb->obj, "dcse");
	if (!dcse)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "dcse not found");
		return -1;
	}
	root = cJSON_CreateObject();
	dcse = cJSON_Duplicate(dcse, 1);
	cJSON* csr = cJSON_CreateObject();
	cJSON_AddItemToObject(root, get_resource_key(RT_CSR), csr);
	cJSON_AddItemToObject(csr, "dcse", dcse);

	oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(1, sizeof(oneM2MPrimitive));
	o2pt->op = OP_UPDATE;
	o2pt->fr = strdup("/" CSE_BASE_RI);
	o2pt->rqi = strdup("update-csr");
	o2pt->rvi = CSE_RVI;
	o2pt->request_pc = root;

	char buf[1024] = { 0 };
	logger("UTIL", LOG_LEVEL_DEBUG, "rtnode: %s", rtnode->uri);

	sprintf(buf, "%s/%s", cJSON_GetObjectItem(rtnode->obj, "csi")->valuestring, CSE_BASE_RI);
	o2pt->to = strdup(buf);

	forwarding_onem2m_resource(o2pt, rtnode);

	free_o2pt(o2pt);
	return 0;
}

/**
 * @brief Build "<cse-id>/<ri>" from a <CSEBaseAnnc> response body.
 *        The value stored in `at` must be the address that uses the ri the
 *        hosting CSE actually assigned, not our deterministic structured URI
 *        (which is only used to *locate* the resource).
 * @return heap string, or NULL when the response carries no ri
 */
static char* cba_url_from_response(const char* poa, cJSON* response_pc)
{
	cJSON* c = cJSON_GetObjectItem(response_pc, get_resource_key(RT_CBA));
	cJSON* ri = c ? cJSON_GetObjectItem(c, "ri") : NULL;
	if (!ri || !cJSON_IsString(ri) || !ri->valuestring)
		return NULL;
	char buf[1024] = { 0 };
	snprintf(buf, sizeof(buf), "%s/%s", poa, ri->valuestring);
	return strdup(buf);
}

/**
 * @brief Search a cJSON tree for an object whose string attribute `attr`
 *        equals `value`.
 */
static cJSON* find_object_by_attr(cJSON* node, const char* attr, const char* value)
{
	if (!node)
		return NULL;

	if (cJSON_IsObject(node))
	{
		cJSON* a = cJSON_GetObjectItem(node, attr);
		if (a && cJSON_IsString(a) && a->valuestring && !strcmp(a->valuestring, value))
			return node;
	}

	if (cJSON_IsObject(node) || cJSON_IsArray(node))
	{
		cJSON* child = NULL;
		cJSON_ArrayForEach(child, node)
		{
			cJSON* found = find_object_by_attr(child, attr, value);
			if (found)
				return found;
		}
	}
	return NULL;
}

/**
 * @brief Find, under `parent_uri` on a remote CSE, the child of type `ty`
 *        whose attribute `attr` equals `value`. The remote CSE assigns its own
 *        rn/ri, so an existing resource cannot be addressed deterministically;
 *        it has to be discovered by an attribute whose value we know.
 * @param csr CSR rtnode of the (next-hop) CSE to query through
 * @param parent_uri SP-relative address of the parent to search under
 * @param use_filter send `attr=value` as a filter criteria so the remote CSE returns only the match;
 *        otherwise fetch every child of type `ty` and match `attr` here
 * @return duplicate of the matching resource (caller cJSON_Delete()s it), or NULL
 */
cJSON* discover_resource_by_attr(RTNode* csr, const char* parent_uri, ResourceType ty, const char* attr, const char* value, bool use_filter)
{
	oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(1, sizeof(oneM2MPrimitive));
	o2pt->fr = strdup("/" CSE_BASE_RI);
	o2pt->to = strdup(parent_uri);
	o2pt->op = OP_RETRIEVE;
	o2pt->rqi = strdup("discover-attr");
	o2pt->rvi = CSE_RVI;
	o2pt->rcn = RCN_ATTRIBUTES_AND_CHILD_RESOURCES;
	o2pt->rcn_explicit = true; // http_forwarding() only puts rcn on the wire when this is set
	o2pt->fc = cJSON_CreateObject();
	cJSON* ty_arr = cJSON_CreateArray();
	cJSON_AddItemToArray(ty_arr, cJSON_CreateNumber(ty));
	cJSON_AddItemToObject(o2pt->fc, "ty", ty_arr);
	cJSON_AddNumberToObject(o2pt->fc, "lvl", 1);
	if (use_filter)
		cJSON_AddStringToObject(o2pt->fc, attr, value);

	int rsc = forwarding_onem2m_resource(o2pt, csr);
	cJSON* found = NULL;
	if (rsc < 4000 && o2pt->response_pc)
	{
		cJSON* match = find_object_by_attr(o2pt->response_pc, attr, value);
		if (match)
			found = cJSON_Duplicate(match, true);
	}
	free_o2pt(o2pt);
	return found;
}

/**
 * @brief Recover the `ri` of a resource that already exists remotely (CREATE
 *        returned CONFLICT); see discover_resource_by_attr().
 * @return heap-allocated `ri` string, or NULL if not found / query failed
 */
char* discover_ri_by_lnk(RTNode* csr, const char* parent_uri, ResourceType ty, const char* lnk_value)
{
	cJSON* res = discover_resource_by_attr(csr, parent_uri, ty, "lnk", lnk_value, true);
	if (!res)
		return NULL;
	cJSON* ri_json = cJSON_GetObjectItem(res, "ri");
	char* ri = (ri_json && cJSON_IsString(ri_json) && ri_json->valuestring) ? strdup(ri_json->valuestring) : NULL;
	cJSON_Delete(res);
	return ri;
}

static const char* csr_csi(RTNode* csr)
{
	cJSON* csi = csr ? cJSON_GetObjectItem(csr->obj, "csi") : NULL;
	return (csi && cJSON_IsString(csi)) ? csi->valuestring : NULL;
}

/**
 * @brief create remote cse
 * @param poa csi of remote cse(SP_RELATIVE)
 * @param cbA_url pointer to store the URL of the created cbA
 * @return 0 if success, -1 if failed
 */
int create_remote_cba(char* poa, char** cbA_url)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "create_remote_cba");

	RTNode *csr = find_csr_rtnode_by_uri(poa);
	if (!csr)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "csr not found");
		return -1;
	}
	
	char target_cb[512] = { 0 };
	snprintf(target_cb, sizeof(target_cb), "%s/-", poa);

	if (!*cbA_url)
	{
	Protocol prot = 0;
	char* host = NULL;
	int port = 0;
	char* path = NULL;
	ResourceAddressingType rat = checkResourceAddressingType(poa);
	if (rat == SP_RELATIVE)
	{
		oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(sizeof(oneM2MPrimitive), 1);
		o2pt->fr = strdup("/" CSE_BASE_RI);
		o2pt->to = strdup(target_cb); // using structured poa
		logger("UTIL", LOG_LEVEL_DEBUG, "create_remote_cba: %s", o2pt->to);
		o2pt->op = OP_CREATE;
		o2pt->ty = RT_CBA;
		o2pt->rqi = strdup("create-cba");
		o2pt->rvi = CSE_RVI;

		cJSON* root = cJSON_CreateObject();
		cJSON* cba = cJSON_CreateObject();
		cJSON_AddItemToObject(root, get_resource_key(RT_CBA), cba); 

		// TODO(rel5): confirm which attributes are actually allowed in the
		// <CSEBaseAnnc> create payload against oneM2M Release 5
		// cJSON_AddStringToObject(cba, "rn", cba_rn);
		
		cJSON_AddItemToObject(cba, "lnk", cJSON_CreateString("/" CSE_BASE_RI "/" CSE_BASE_NAME));
		cJSON* srv = cJSON_Duplicate(cJSON_GetObjectItem(rt->cb->obj, "srv"), true);
		cJSON_AddItemToObject(cba, "srv", srv);
		// the cbA lives on the remote CSE: acpi must point back to the ACPs hosted here
		cJSON* cb_acpi = NULL;
		cJSON_ArrayForEach(cb_acpi, cJSON_GetObjectItem(rt->cb->obj, "acpi"))
		{
			char* sp = cJSON_IsString(cb_acpi) ? toSpRelative(cb_acpi->valuestring) : NULL;
			if (!sp)
				continue;
			cJSON* acpi = cJSON_GetObjectItem(cba, "acpi");
			if (!acpi)
				acpi = cJSON_AddArrayToObject(cba, "acpi");
			cJSON_AddItemToArray(acpi, cJSON_CreateString(sp));
			free(sp);
		}
		char* cba_et = get_local_time(DEFAULT_EXPIRE_TIME);
		cJSON_AddStringToObject(cba, "et", cba_et);
		free(cba_et);
		// cJSON_AddItemToObject(cba, "ty", cJSON_CreateNumber(RT_CBA));

		o2pt->request_pc = root;
		int crsc = forwarding_onem2m_resource(o2pt, csr);
		if (crsc < 4000)
		{
			// Newly created: store the address built from the ri the hosting CSE assigned.
			*cbA_url = cba_url_from_response(poa, o2pt->response_pc);
		}
		else if (crsc == RSC_CONFLICT)
		{
			// Already exists remotely even though our local cache had nothing for
			// this csi. We cannot guess its address (the remote assigns its own
			// rn/ri), so discover it by the `lnk` value we just tried to create.
			char* existing_ri = discover_ri_by_lnk(csr, target_cb, RT_CBA, "/" CSE_BASE_RI "/" CSE_BASE_NAME);
			// # Todo: if request using structured lnk fails, should try to request using unstructured lnk
			if (existing_ri)
			{
				char buf[1024] = { 0 };
				snprintf(buf, sizeof(buf), "%s/%s", poa, existing_ri);
				*cbA_url = strdup(buf);
				free(existing_ri);
				logger("UTIL", LOG_LEVEL_DEBUG, "cbA conflict; recovered via discovery: %s", *cbA_url);
			}
			else
			{
				logger("UTIL", LOG_LEVEL_ERROR, "cbA conflict but existing resource not found via discovery");
			}
		}
		else
		{
			logger("UTIL", LOG_LEVEL_ERROR, "cbA creation failed (rsc %d)", crsc);
		}
		free_o2pt(o2pt);
	}
	else if (rat == ABSOLUTE)
	{
		// ABSOLUTE
	}
	else if (rat == -1)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "poa is invalid");
	}
	} // end if (!*cbA_url) — recreate block

	if (!*cbA_url)
	{
		return -1;
	}

	cJSON* at = cJSON_GetObjectItem(rt->cb->obj, "at");
	if (!at)
	{
		at = cJSON_CreateArray();
		cJSON_AddItemToObject(rt->cb->obj, "at", at);
	}
	cJSON_AddItemToArray(at, cJSON_CreateString(*cbA_url));
	db_update_resource(rt->cb->obj, CSE_BASE_RI, RT_CSE);
	logger("UTIL", LOG_LEVEL_DEBUG, "cbA Created/ target: %s", *cbA_url);
	return 0;
}

/**
 * @brief UPDATE the announceTo of a neighbor-hosted <remoteCSE> (the one that
 *        represents us). The neighbor treats it like any announceable resource
 *        and (de)announces the <remoteCSE> to the listed CSEs.
 * @param at_list full announceTo to set (an empty list is sent as null)
 * @param resp_at out: duplicate of the `at` the neighbor answered with, or NULL
 * @return response status code
 */
static int update_neighbor_csr_at(RTNode* nb, const char* csr_uri, cJSON* at_list, cJSON** resp_at)
{
	oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(1, sizeof(oneM2MPrimitive));
	o2pt->fr = strdup("/" CSE_BASE_RI);
	o2pt->to = strdup(csr_uri);
	o2pt->op = OP_UPDATE;
	o2pt->rqi = strdup("update-csr-at");
	o2pt->rvi = CSE_RVI;

	cJSON* root = cJSON_CreateObject();
	cJSON* csr = cJSON_CreateObject();
	cJSON_AddItemToObject(root, get_resource_key(RT_CSR), csr);
	if (cJSON_GetArraySize(at_list) > 0)
		cJSON_AddItemToObject(csr, "at", cJSON_Duplicate(at_list, true));
	else
		cJSON_AddItemToObject(csr, "at", cJSON_CreateNull());
	o2pt->request_pc = root;

	if (resp_at)
		*resp_at = NULL;
	int rsc = forwarding_onem2m_resource(o2pt, nb);
	if (rsc < 4000 && resp_at && o2pt->response_pc)
	{
		cJSON* c = cJSON_GetObjectItem(o2pt->response_pc, get_resource_key(RT_CSR));
		cJSON* a = c ? cJSON_GetObjectItem(c, "at") : NULL;
		if (a && cJSON_IsArray(a))
			*resp_at = cJSON_Duplicate(a, true);
	}
	free_o2pt(o2pt);
	return rsc;
}

/**
 * @brief R2 landing point (the R2 counterpart of create_remote_cba): find, or
 *        make the neighbor create, the resource under which everything
 *        announced to `target_csi` is placed. R2 has no <CSEBaseAnnc>, so:
 *          1) target is directly connected (Registrar or Registree): reuse the
 *             real <remoteCSE> that represents us on the target;
 *          2) otherwise the target is reached through a neighbor (Registree if
 *             the target is our descendant, else Registrar) that hosts a
 *             <remoteCSE> representing us; if its announceTo already covers
 *             the target (and that <remoteCSEAnnc> still exists), reuse it;
 *          3) otherwise UPDATE that <remoteCSE>'s announceTo to add the target,
 *             which makes the neighbor create the <remoteCSEAnnc>.
 * @param target_csi csi of the CSE to announce to
 * @param csrA_url pointer to store the "<csi>/<ri>" of the landing resource
 * @return 0 if success, -1 if failed
 */
int create_remote_csra(char* target_csi, char** csrA_url)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "create_remote_csra: %s", target_csi);
	*csrA_url = NULL;

	// Neighbor through which the target is reached, walking the registration graph:
	// a Registree whose csi/dcse covers the target means the target is our
	// descendant; otherwise the Registrar.
	bool is_descendant = false;
	RTNode* nb = NULL;
	for (NodeList* l = rt->csr_list; l && !nb; l = l->next)
	{
		if (l->rtnode == rt->registrar_csr)
			continue;
		const char* csi = csr_csi(l->rtnode);
		bool hit = csi && !strcmp(csi, target_csi);
		cJSON* d = NULL;
		cJSON_ArrayForEach(d, cJSON_GetObjectItem(l->rtnode->obj, "dcse"))
		{
			if (cJSON_IsString(d) && !strcmp(d->valuestring, target_csi))
				hit = true;
		}
		if (hit)
			nb = l->rtnode;
	}
	if (nb)
		is_descendant = true;
	else
		nb = rt->registrar_csr;
	const char* nb_csi = csr_csi(nb);
	if (!nb || !nb_csi)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "no neighbor CSE toward %s", target_csi);
		return -1;
	}
	logger("UTIL", LOG_LEVEL_DEBUG, "landing toward %s via %s (%s)", target_csi, nb_csi,
		   is_descendant ? "Registree: target is a descendant" : "Registrar");

	const char* my_csi = "/" CSE_BASE_RI;
	char nb_cb[512];
	snprintf(nb_cb, sizeof(nb_cb), "%s/-", nb_csi);

	// the <remoteCSE> hosted by the neighbor that represents us
	cJSON* rcse = discover_resource_by_attr(nb, nb_cb, RT_CSR, "csi", my_csi, false); // no csi filter: not every CSE (tiny included) supports one
	cJSON* ri_json = rcse ? cJSON_GetObjectItem(rcse, "ri") : NULL;
	if (!ri_json || !cJSON_IsString(ri_json) || !ri_json->valuestring)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "<remoteCSE> representing us not found on %s", nb_csi);
		cJSON_Delete(rcse);
		return -1;
	}

	char buf[1024];
	// 1) directly connected: the <remoteCSE> itself is the landing point
	if (!strcmp(nb_csi, target_csi))
	{
		snprintf(buf, sizeof(buf), "%s/%s", target_csi, ri_json->valuestring);
		*csrA_url = strdup(buf);
		cJSON_Delete(rcse);
		return 0;
	}

	// 2) already self-announced toward the target?
	cJSON* cur_at = cJSON_GetObjectItem(rcse, "at");
	cJSON* e = NULL;
	const char* hit = NULL;
	cJSON_ArrayForEach(e, cur_at)
	{
		if (cJSON_IsString(e) && checkResourceCseID(e->valuestring, target_csi))
		{
			hit = e->valuestring;
			break;
		}
	}
	if (hit)
	{
		// the neighbor records it as announced; make sure it still exists
		oneM2MPrimitive* vo = (oneM2MPrimitive*)calloc(1, sizeof(oneM2MPrimitive));
		vo->fr = strdup(my_csi);
		vo->to = strdup(hit);
		vo->op = OP_RETRIEVE;
		vo->rqi = strdup("verify-csra");
		vo->rvi = CSE_RVI;
		int vrsc = forwarding_onem2m_resource(vo, nb);
		free_o2pt(vo);
		if (vrsc < 4000)
		{
			*csrA_url = strdup(hit);
			cJSON_Delete(rcse);
			return 0;
		}
	}

	// 3) announce the neighbor's <remoteCSE> to the target
	char csr_uri[512];
	snprintf(csr_uri, sizeof(csr_uri), "%s/%s", nb_csi, ri_json->valuestring);

	cJSON* next_at = cJSON_CreateArray();
	cJSON_ArrayForEach(e, cur_at)
	{
		if (cJSON_IsString(e) && e->valuestring && !(hit && !strcmp(e->valuestring, hit)))
			cJSON_AddItemToArray(next_at, cJSON_CreateString(e->valuestring));
	}

	int result = -1;
	cJSON* resp_at = NULL;
	if (hit)
	{
		// stale record: let the neighbor drop it before announcing again
		int drop_rsc = update_neighbor_csr_at(nb, csr_uri, next_at, NULL);
		if (drop_rsc >= 4000)
		{
			logger("UTIL", LOG_LEVEL_ERROR, "dropping stale announcement toward %s failed (rsc %d)", target_csi, drop_rsc);
			goto out;
		}
	}
	cJSON_AddItemToArray(next_at, cJSON_CreateString(target_csi));
	{
		int rsc = update_neighbor_csr_at(nb, csr_uri, next_at, &resp_at);
		const char* new_hit = NULL;
		cJSON_ArrayForEach(e, resp_at)
		{
			if (rsc < 4000 && cJSON_IsString(e) && checkResourceCseID(e->valuestring, target_csi))
			{
				new_hit = e->valuestring;
				break;
			}
		}
		if (!new_hit)
		{
			logger("UTIL", LOG_LEVEL_ERROR, "self-announce toward %s via %s failed (rsc %d)", target_csi, nb_csi, rsc);
			goto out;
		}
		*csrA_url = strdup(new_hit);
		result = 0;
	}

out:
	cJSON_Delete(resp_at);
	cJSON_Delete(next_at);
	cJSON_Delete(rcse);
	return result;
}

int handle_annc_create(oneM2MPrimitive *o2pt, RTNode *parent_rtnode, cJSON *resource_obj, cJSON *at_obj, cJSON *final_at)
{
	if (!parent_rtnode)
		return 1;
	if (!final_at)
		return 1;
	if (at_obj == NULL)
		return 0;
	cJSON* at = NULL;
	char* at_str = NULL;
	cJSON_ArrayForEach(at, cJSON_GetObjectItem(resource_obj, "at"))
	{
		at_str = create_remote_annc(o2pt, parent_rtnode, resource_obj, at->valuestring);
		if (!at_str)
		{
			continue;
		}
		cJSON_AddItemToArray(final_at, cJSON_CreateString(at_str));
	}

	return 0;
}

int handle_annc_update(oneM2MPrimitive *o2pt, RTNode *target_rtnode, cJSON *at_obj, cJSON *final_at)
{
	if (at_obj == NULL)
		return 0;

	cJSON* original_at_list = cJSON_GetObjectItem(target_rtnode->obj, "at");
	cJSON* register_at_list = cJSON_CreateArray();
	cJSON* delete_at_list = cJSON_CreateArray();
	cJSON* new_at = NULL;
	cJSON* at = NULL;
	// remove at which was already there
	cJSON_ArrayForEach(new_at, at_obj)
	{
		// Check uri or csi
		ResourceAddressingType RAT = checkResourceAddressingType(new_at->valuestring);
		char* csi = NULL;
		bool is_uri = false;
		if (RAT == ABSOLUTE) {  
			char *ptr = strchr(new_at->valuestring+2, '/');
			ptr = strchr(ptr+1,'/');
			if (ptr && ptr+1 != NULL) {
				is_uri = true;
			} else if (isSPIDLocal(new_at->valuestring)) {
				csi = strchr(new_at->valuestring+2, '/');
			} else {
				csi = new_at->valuestring;
			}
		} else if(RAT == SP_RELATIVE) {
			char *ptr = strchr(new_at->valuestring+1, '/');
			if (ptr && ptr+1 != NULL) {
				is_uri = true;
			} else {
				csi = new_at->valuestring;
			}
		} else {
			continue;
		}

		cJSON_ArrayForEach(at, original_at_list)
		{
			if (is_uri) {
				size_t length = strlen(new_at->valuestring);
				length = length > strlen(at->valuestring) ? length: strlen(at->valuestring);
				if (strncmp(new_at->valuestring, at->valuestring, length) == 0)
				{
					// if already registered
					break;
				}
			} else {
				if (checkResourceCseID(at->valuestring, csi))
				{
					// if already registered
					break;
				}
			}
		}
		if (at == NULL)
		{
			cJSON_AddItemToArray(register_at_list, cJSON_CreateString(new_at->valuestring));
		}
	}
	// remove at which was not in new at list
	cJSON_ArrayForEach(at, original_at_list)
	{
		cJSON_ArrayForEach(new_at, at_obj)
		{
			// Check uri or csi
			ResourceAddressingType RAT = checkResourceAddressingType(new_at->valuestring);
			char* csi = NULL;
			bool is_uri = false;
			if (RAT == ABSOLUTE) {  
				char *ptr = strchr(new_at->valuestring+2, '/');
				ptr = strchr(ptr+1,'/');
				if (ptr && ptr+1 != NULL) {
					is_uri = true;
				} else if (isSPIDLocal(new_at->valuestring)) {
					csi = strchr(new_at->valuestring+2, '/');
				} else {
					csi = new_at->valuestring;
				}
			} else if(RAT == SP_RELATIVE) {
				char *ptr = strchr(new_at->valuestring+1, '/');
				if (ptr && ptr+1 != NULL) {
					is_uri = true;
				} else {
					csi = new_at->valuestring;
				}
			}

			if (is_uri) {
				if (strncmp(new_at->valuestring, at->valuestring, strlen(at->valuestring)) == 0)
				{
					break;
				}
			} else {
				if (checkResourceCseID(at->valuestring, csi))
				{
					break;
				}
			}
		}
		if (new_at == NULL)
		{
			cJSON_AddItemToArray(delete_at_list, cJSON_CreateString(at->valuestring));
		}
		else
		{
			cJSON_AddItemToArray(final_at, cJSON_CreateString(at->valuestring));
		}
	}

	char *ral_dbg = cJSON_PrintUnformatted(register_at_list);
	logger("UTIL", LOG_LEVEL_DEBUG, "register_at_list: %s", ral_dbg ? ral_dbg : "(null)");
	free(ral_dbg);
	char *dal_dbg = cJSON_PrintUnformatted(delete_at_list);
	logger("UTIL", LOG_LEVEL_DEBUG, "delete_at_list: %s", dal_dbg ? dal_dbg : "(null)");
	free(dal_dbg);

	// deregister removed remote annc; a target whose DELETE fails is kept in `at`
	if (cJSON_GetArraySize(delete_at_list) > 0)
	{
		deregister_remote_annc(target_rtnode, delete_at_list, final_at);
	}

	cJSON_Delete(delete_at_list);
	char* at_str = NULL;

	if (cJSON_GetArraySize(register_at_list) > 0)
	{
		cJSON* pjson = NULL;
		cJSON_ArrayForEach(pjson, register_at_list)
		{
			at_str = create_remote_annc(o2pt, target_rtnode->parent, target_rtnode->obj, pjson->valuestring);
			if (!at_str)
			{
				continue;
			}

			cJSON_AddItemToArray(final_at, cJSON_CreateString(at_str));
		}
	}
	return 0;
}

void process_annc_at_update(oneM2MPrimitive *o2pt, RTNode *target_rtnode, cJSON *body)
{
	cJSON *at = cJSON_GetObjectItem(body, "at");
	if (!at)
		return;

	if (cJSON_IsNull(at))
	{
		cJSON *kept = cJSON_CreateArray();
		handle_annc_update(o2pt, target_rtnode, at, kept);
		if (cJSON_GetArraySize(kept) > 0)
		{
			cJSON_DeleteItemFromObject(body, "at");
			cJSON_AddItemToObject(body, "at", kept);
		}
		else
		{
			cJSON_Delete(kept);
			if (!cJSON_GetObjectItem(target_rtnode->obj, "at"))
				cJSON_DeleteItemFromObject(body, "at");
		}
		return;
	}

	cJSON *final_at = cJSON_CreateArray();
	handle_annc_update(o2pt, target_rtnode, at, final_at);
	cJSON_DeleteItemFromObject(body, "at");
	if (cJSON_GetArraySize(final_at) > 0)
	{
		cJSON_AddItemToObject(body, "at", final_at);
	}
	else
	{
		cJSON_Delete(final_at);
		cJSON_AddItemToObject(body, "at", cJSON_CreateNull());
		db_clear_attribute(get_ri_rtnode(target_rtnode), target_rtnode->ty, "at");
	}
}

/**
 * @brief delete remote annc resources
 * @param target_rtnode target rtnode
 * @param delete_at_list cJSON Array of announceTo entries to de-announce
 * @param keep_out  optional cJSON array; each entry whose remote DELETE failed
 *                  is appended here so the caller can keep it in the resource's
 *                  `at` (i.e. a failed de-announce is ignored, not lost)
 * @return 0 always (individual failures are logged and skipped)
 */
int deregister_remote_annc(RTNode* target_rtnode, cJSON* delete_at_list, cJSON* keep_out)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "deregister_remote_annc");

	cJSON* at = NULL;
	cJSON_ArrayForEach(at, delete_at_list)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "at: %s", at->valuestring);
		if (at->valuestring[0] == '/')
		{
			oneM2MPrimitive* o2pt = (oneM2MPrimitive*)calloc(sizeof(oneM2MPrimitive), 1);
			o2pt->fr = strdup("/" CSE_BASE_RI);
			o2pt->to = strdup(at->valuestring);
			o2pt->op = OP_DELETE;
			o2pt->ty = target_rtnode->ty + 10000;
			o2pt->rqi = strdup("delete-annc");
			o2pt->rvi = CSE_RVI;
			send_onem2m_request(o2pt, at->valuestring);
			int rsc = o2pt->rsc;
			free_o2pt(o2pt);

			// RSC_NOT_FOUND == already gone remotely -> treat as success
			if (rsc != RSC_DELETED && rsc != RSC_NOT_FOUND)
			{
				logger("UTIL", LOG_LEVEL_WARN, "de-announce failed (rsc %d), keeping %s", rsc, at->valuestring);
				if (keep_out)
					cJSON_AddItemToArray(keep_out, cJSON_CreateString(at->valuestring));
				continue;   // skip local cleanup, move on to the next target
			}
		}
		char* tokPtr;
		char* ptr = strtok_r(at->valuestring + 1, "/", &tokPtr);
		removeChildAnnc(target_rtnode, at->valuestring);
		*ptr = '/';
	}
	return 0;
}

void removeChildAnnc(RTNode* parent_rtnode, char* at)
{
	RTNode* rtnode = parent_rtnode->child;
	cJSON* at_obj = NULL;
	logger("UTIL", LOG_LEVEL_DEBUG, "removeChildAnnc %s", parent_rtnode->uri);
	while (rtnode)
	{
		if (rtnode->child)
		{
			removeChildAnnc(rtnode, at);
		}
		if (rtnode->ty == RT_CNT)
		{
			RTNode* cin_list = db_get_cin_rtnode_list(rtnode);
			RTNode* cin = cin_list;

			while (cin)
			{
				cJSON* pjson = NULL;
				at_obj = cJSON_GetObjectItem(cin->obj, "at");
				if (!at_obj)
				{
					cin = cin->sibling_right;
					continue;
				}
				cJSON* new_at = cJSON_CreateArray();
				cJSON_ArrayForEach(pjson, at_obj)
				{
					if (!strncmp(pjson->valuestring, at, strlen(at)))
					{
						continue;
					}
					cJSON_AddItemToArray(new_at, cJSON_CreateString(pjson->valuestring));
				}
				cJSON_DeleteItemFromObject(cin->obj, "at");
				// The last announcement to this CSE just went away: announceTo
				// has nothing left to hold, so the attribute goes rather than
				// staying behind as an empty array.
				if (cJSON_GetArraySize(new_at) > 0)
				{
					cJSON_AddItemToObject(cin->obj, "at", new_at);
				}
				else
				{
					cJSON_Delete(new_at);
					db_clear_attribute(cJSON_GetObjectItem(cin->obj, "ri")->valuestring, cin->ty, "at");
				}
				db_update_resource(cin->obj, cJSON_GetObjectItem(cin->obj, "ri")->valuestring, cin->ty);
				cin = cin->sibling_right;
			}

			free_rtnode_list(cin_list);
		}
		cJSON* pjson = NULL;
		cJSON* new_at = cJSON_CreateArray();
		at_obj = cJSON_GetObjectItem(rtnode->obj, "at");
		if (!at_obj)
		{
			rtnode = rtnode->sibling_right;
			continue;
		}
		cJSON_ArrayForEach(pjson, at_obj)
		{
			if (checkResourceCseID(pjson->valuestring, at))
			{
				continue;
			}
			cJSON_AddItemToArray(new_at, cJSON_CreateString(pjson->valuestring));
		}
		cJSON_DeleteItemFromObject(rtnode->obj, "at");
		if (cJSON_GetArraySize(new_at) > 0)
		{
			cJSON_AddItemToObject(rtnode->obj, "at", new_at);
		}
		else
		{
			cJSON_Delete(new_at);
			db_clear_attribute(cJSON_GetObjectItem(rtnode->obj, "ri")->valuestring, rtnode->ty, "at");
		}
		db_update_resource(rtnode->obj, cJSON_GetObjectItem(rtnode->obj, "ri")->valuestring, rtnode->ty);
		rtnode = rtnode->sibling_right;
	}
}

// ── Announced-attribute classification (ANNC_ATTR_TABLE, TS-0001 §9.6.x) ──
// MA = always projected; OA = projected only if in `aa`; anything else = NA.

static const char *const *annc_ma_fields(ResourceType ty)
{
	for (int i = 0; ANNC_ATTR_TABLE[i].ty != RT_MIXED; i++)
		if (ANNC_ATTR_TABLE[i].ty == ty) return ANNC_ATTR_TABLE[i].ma;
	return NULL;
}

static const char *const *annc_oa_fields(ResourceType ty)
{
	for (int i = 0; ANNC_ATTR_TABLE[i].ty != RT_MIXED; i++)
		if (ANNC_ATTR_TABLE[i].ty == ty) return ANNC_ATTR_TABLE[i].oa;
	return NULL;
}

static bool str_in(const char *const *list, const char *n)
{
	for (int i = 0; list && list[i]; i++)
		if (!strcmp(list[i], n)) return true;
	return false;
}

static bool annc_attr_is_ma(ResourceType ty, const char *n) { return str_in(annc_ma_fields(ty), n); }

/**
 * @brief Is `n` a specialization-specific attribute ([customAttribute], TS-0001 table
 *        9.6.35-2) of the <flexContainer> specialization `cnd`? Those are OA, but their
 *        names come from the specialization rather than from ANNC_ATTR_TABLE, so they
 *        are looked up in the SDT definition the same way sdt_validate_fcnt() does.
 * @param cnd containerDefinition of the resource, NULL if unknown
 */
static bool annc_attr_is_fcnt_custom(ResourceType ty, const char *cnd, const char *n)
{
	if ((ty != RT_FCNT && ty != RT_FCNTA) || !cnd || is_standard_fcnt_attribute(n))
		return false;

	SDTDef *def = sdt_find_by_cnd(cnd);
	if (!def || !def->attributes)
		return false;

	cJSON *attr_def = NULL;
	cJSON_ArrayForEach(attr_def, def->attributes)
	{
		cJSON *sname = cJSON_GetObjectItem(attr_def, "sname");
		if (cJSON_IsString(sname) && sname->valuestring && !strcmp(sname->valuestring, n))
			return true;
	}
	return false;
}

static bool annc_attr_is_oa(ResourceType ty, const char *cnd, const char *n)
{
	return str_in(annc_oa_fields(ty), n) || annc_attr_is_fcnt_custom(ty, cnd, n);
}

// containerDefinition of `obj`, or NULL: only a <flexContainer> has one
static const char *resource_cnd(cJSON *obj)
{
	cJSON *cnd = cJSON_GetObjectItem(obj, "cnd");
	return (cJSON_IsString(cnd) && cnd->valuestring) ? cnd->valuestring : NULL;
}

/**
 * @brief Resource key of the announced variant of `obj`. A <flexContainer> announces
 *        as "<specialization>Annc" (TS-0004 table 6.3.4.2.1-1, annex J), e.g.
 *        "cod:tempe" -> "cod:tempeAnnc"; every other type uses the fixed short name
 *        of its announced resource type.
 * @param ty resource type of `obj` (original or announced variant)
 * @param buf caller-provided buffer, used only for the <flexContainer> case
 * @return key, either static or `buf`
 */
const char *get_annc_resource_key(cJSON *obj, ResourceType ty, char *buf, size_t buflen)
{
	ResourceType annc_ty = (ty > 10000) ? ty : ty + 10000;
	if (annc_ty == RT_FCNTA)
	{
		const char *sn = get_fcnt_response_key(obj, RT_FCNT);
		if (sn && strcmp(sn, get_resource_key(RT_FCNT)))
		{
			snprintf(buf, buflen, "%sAnnc", sn);
			return buf;
		}
	}
	return get_resource_key(annc_ty);
}

// Copy `name` from `src` to `dst` (deep, once) if present on `src`.
static void annc_copy(cJSON *dst, cJSON *src, const char *name)
{
	cJSON *v;
	if (!cJSON_GetObjectItem(dst, name) && (v = cJSON_GetObjectItem(src, name)))
		cJSON_AddItemToObject(dst, name, cJSON_Duplicate(v, true));
}

static void addr_list_to_sp_relative(cJSON *list)
{
	cJSON *e;
	cJSON_ArrayForEach(e, list)
	{
		// "all" is a keyword, not an address
		if (!cJSON_IsString(e) || !e->valuestring || !strcmp(e->valuestring, "all"))
			continue;
		char *sp = toSpRelative(e->valuestring);
		if (sp)
		{
			cJSON_SetValuestring(e, sp);
			free(sp);
		}
	}
}

// The annc lives on the remote CSE, which resolves CSE-relative IDs against its
// own tree: acpi must point back to the ACPs hosted here, and pv/pvs acor must
// name originators relative to this CSE.
static void annc_ids_to_sp_relative(cJSON *annc)
{
	addr_list_to_sp_relative(cJSON_GetObjectItem(annc, "acpi"));

	const char *privs[] = { "pv", "pvs" };
	for (int i = 0; i < 2; i++)
	{
		cJSON *acr;
		cJSON_ArrayForEach(acr, cJSON_GetObjectItem(cJSON_GetObjectItem(annc, privs[i]), "acr"))
			addr_list_to_sp_relative(cJSON_GetObjectItem(acr, "acor"));
	}
}

int build_annc_attrs(cJSON *dst, cJSON *src, ResourceType ty)
{
	const char *const *ma = annc_ma_fields(ty);
	for (int i = 0; ma && ma[i]; i++)
		annc_copy(dst, src, ma[i]);

	cJSON *a;
	cJSON_ArrayForEach(a, cJSON_GetObjectItem(src, "aa"))
	{
		if (cJSON_IsString(a) && a->valuestring && annc_attr_is_oa(ty, resource_cnd(src), a->valuestring))
			annc_copy(dst, src, a->valuestring);
		// non-OA entries are silently ignored (already filtered by validate_aa)
	}
	annc_ids_to_sp_relative(dst);
	return 0;
}

// Whether `name` is an attribute of resource type `ty` at all (announceable or not).
// A type missing from ATTRIBUTES is not checked (treated as known).
static bool is_resource_attribute(ResourceType ty, const char *name)
{
	extern cJSON *ATTRIBUTES;
	cJSON *attrs = cJSON_GetObjectItem(ATTRIBUTES, get_resource_key(ty));
	if (!attrs)
		return true;
	return cJSON_GetObjectItem(attrs, name) || cJSON_GetObjectItem(cJSON_GetObjectItem(ATTRIBUTES, "general"), name);
}

/**
 * @brief Filter `aa` down to the OA attributes of `resource`, rejecting names that are
 *        not attributes of the type at all (TS-0001 10.2.13.7).
 * @param stored on UPDATE, the stored resource: `resource` is then only the request
 *        content, which for a <flexContainer> does not carry the `cnd` the
 *        specialization attributes are looked up by. NULL on CREATE.
 */
int validate_aa(oneM2MPrimitive *o2pt, cJSON *resource, ResourceType ty, cJSON *stored)
{
	cJSON *aa = cJSON_GetObjectItem(resource, "aa");
	if (!aa || cJSON_IsNull(aa))
		return RSC_OK;

	const char *cnd = resource_cnd(resource);
	if (!cnd && stored)
		cnd = resource_cnd(stored);

	cJSON *kept = cJSON_CreateArray();
	cJSON *e = NULL;
	cJSON_ArrayForEach(e, aa)   // no-op if `aa` is not an array
	{
		if (!cJSON_IsString(e) || !e->valuestring ||
			!(annc_attr_is_oa(ty, cnd, e->valuestring) || is_resource_attribute(ty, e->valuestring)))
		{
			cJSON_Delete(kept);
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `aa` is invalid");
		}
		if (annc_attr_is_oa(ty, cnd, e->valuestring))
			cJSON_AddItemToArray(kept, cJSON_CreateString(e->valuestring));
		// existing but NA / MA attributes -> silently dropped
	}

	if (cJSON_GetArraySize(kept) > 0)
	{
		cJSON_ReplaceItemInObject(resource, "aa", kept);
	}
	else
	{
		// nothing announceable remains
		cJSON_Delete(kept);
		if (o2pt && o2pt->op == OP_UPDATE)
			// keep an explicit null so update_resource() removes `aa` from the
			// stored resource (rather than leaving a stale list)
			cJSON_ReplaceItemInObject(resource, "aa", cJSON_CreateNull());
		else
			// CREATE: just don't store `aa` at all (no `aa: null` in the response)
			cJSON_DeleteItemFromObject(resource, "aa");
	}
	return RSC_OK;
}

void announce_to_annc(oneM2MPrimitive *o2pt, RTNode *target_rtnode, cJSON *prev_aa, cJSON *upd_body)
{
	logger("UTIL", LOG_LEVEL_DEBUG, "announce_to_annc");

	ResourceType ty = target_rtnode->ty;
	if (ty >= 10000) // an announced resource is never itself re-announced
		return;

	cJSON *at_list = cJSON_GetObjectItem(target_rtnode->obj, "at");
	if (!at_list || cJSON_GetArraySize(at_list) == 0)
		return;

	cJSON *src = target_rtnode->obj;                    // post-update values
	cJSON *new_aa = cJSON_GetObjectItem(src, "aa");
	cJSON *it, *v;

	cJSON *resource = cJSON_CreateObject();

	// announcementSyncType (ast) is an R4 attribute: never propagate it below R4
	bool annc_ast = false;
#if CSE_RVI >= RVI_4
	annc_ast = (o2pt->rvi >= RVI_4);
#endif

	// (1) Mandatory-Announced attributes changed by this UPDATE -> new value.
	// `upd_body` is the update request content captured before the resource
	// handler consumed it.
	cJSON_ArrayForEach(it, upd_body)
	{
		if (!it->string) continue;
		if (!annc_attr_is_ma(ty, it->string)) continue;
		if (!annc_ast && !strcmp(it->string, "ast")) continue;
		if ((v = cJSON_GetObjectItem(src, it->string)))
			cJSON_AddItemToObject(resource, it->string, cJSON_Duplicate(v, true));
		else if (cJSON_IsNull(it))
			cJSON_AddItemToObject(resource, it->string, cJSON_CreateNull());
	}

	// (2) currently Optionally-Announced attributes (in aa) -> current value, or
	//     null when this update deleted them from the original (`{"attr": null}`)
	cJSON_ArrayForEach(it, new_aa)
	{
		if (!cJSON_IsString(it) || !it->valuestring) continue;
		if (!annc_attr_is_oa(ty, resource_cnd(src), it->valuestring)) continue;
		if (cJSON_GetObjectItem(resource, it->valuestring)) continue;
		if ((v = cJSON_GetObjectItem(src, it->valuestring)))
			cJSON_AddItemToObject(resource, it->valuestring, cJSON_Duplicate(v, true));
		else if (cJSON_IsNull(cJSON_GetObjectItem(upd_body, it->valuestring)))
			cJSON_AddItemToObject(resource, it->valuestring, cJSON_CreateNull());
	}

	// (3) Optionally-Announced attributes removed from aa -> delete on the annc (null)
	cJSON_ArrayForEach(it, prev_aa)
	{
		if (!cJSON_IsString(it) || !it->valuestring) continue;
		if (cJSON_getArrayIdx(new_aa, it->valuestring) != -1) continue; // still announced
		if (cJSON_GetObjectItem(resource, it->valuestring)) continue;
		cJSON_AddItemToObject(resource, it->valuestring, cJSON_CreateNull());
	}

	annc_ids_to_sp_relative(resource);

	if (cJSON_GetArraySize(resource) == 0)
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "announce_to_annc: nothing to propagate");
		cJSON_Delete(resource);
		return;
	}

	cJSON *root = cJSON_CreateObject();
	char annc_key[128];
	cJSON_AddItemToObject(root, get_annc_resource_key(src, ty, annc_key, sizeof(annc_key)), resource);

	char *come_from = strdup(o2pt->fr ? o2pt->fr : "");
	oneM2MPrimitive *req = (oneM2MPrimitive *)calloc(1, sizeof(oneM2MPrimitive));
	req->op = OP_UPDATE;
	req->fr = strdup("/" CSE_BASE_RI);
	req->ty = ty + 10000;
	req->rvi = CSE_RVI;
	req->rqi = strdup("update_announce");
	req->request_pc = root;
	req->isForwarding = true;

	cJSON *at;
	cJSON_ArrayForEach(at, at_list)
	{
		if (!cJSON_IsString(at) || at->valuestring[0] != '/') continue;
		if (checkResourceCseID(at->valuestring, come_from))
		{
			logger("UTIL", LOG_LEVEL_DEBUG, "Skipping announce back to originator CSE %s", come_from);
			continue;
		}
		logger("UTIL", LOG_LEVEL_INFO, "announce update -> %s", at->valuestring);
		req->to = strdup(at->valuestring);
		send_onem2m_request(req, at->valuestring);
		free(req->to);
		req->to = NULL;
	}
	req->request_pc = NULL;
	free_o2pt(req);
	cJSON_Delete(root);
	free(come_from);
}

/**
 * @brief Parse m2m:pointOfAccess
 * @param poa_str m2m:pointOfAccess string
 * @param prot Protocol
 * @param host Host - char pointer
 * @param port Port - Integer(Initalized with 0)
 * @param path Path - char pointer
 * @remark all parameters should be freed by caller
 * @return 0 on success, -1 on failure
 */
int parsePoa(char* poa_str, Protocol* prot, char** host, int* port, char** path)
{
	static const struct
	{
		const char* scheme;
		Protocol prot;
		int port;
	} schemes[] = {
		{"http://", PROT_HTTP, 80},
		{"https://", PROT_HTTPS, 443},
		{"mqtt://", PROT_MQTT, 1883},
		{"coap://", PROT_COAP, 5683},
		{"coaps://", PROT_COAPS, 5684},
		{"wss://", PROT_WSS, 443},
		{"ws://", PROT_WS, 80},
	};
	int default_port = 0;
	char* authority = NULL;

	for (size_t i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++)
	{
		size_t len = strlen(schemes[i].scheme);
		if (!strncmp(poa_str, schemes[i].scheme, len))
		{
			*prot = schemes[i].prot;
			default_port = schemes[i].port;
			authority = poa_str + len;
			break;
		}
	}
	if (!authority)
		return -1;

	char* slash = strchr(authority, '/');
	size_t authority_len = slash ? (size_t)(slash - authority) : strlen(authority);
	char* colon = memchr(authority, ':', authority_len);
	size_t host_len = colon ? (size_t)(colon - authority) : authority_len;

	*port = colon ? atoi(colon + 1) : 0;
	if (*port == 0)
		*port = default_port;
	*host = strndup(authority, host_len);
	*path = strdup(slash ? slash : "/");
	return 0;
}

ResourceAddressingType checkResourceAddressingType(char* uri)
{
	if (uri == NULL)
	{
		return -1;
	}
	if (uri[0] == '/' && uri[1] == '/')
	{
		return ABSOLUTE;
	}
	else if (uri[0] == '/')
	{
		return SP_RELATIVE;
	}
	//ws is temporary added
	else if (strncmp(uri, "http://", 7) == 0 || strncmp(uri, "https://", 8) == 0 || strncmp(uri, "mqtt://", 7) == 0 || strncmp(uri, "coap://", 7) == 0 || strncmp(uri, "coaps://", 8) == 0|| strncmp(uri, "wss://", 6) == 0|| strncmp(uri, "ws://", 5) == 0)
	{
		return PROTOCOL_BINDING;
	}
	else
	{
		return CSE_RELATIVE;
	}

	return -1;
}

/**
 * @brief check csi for resource
 * @param resourceUri resource uri
 * @param cseID cseID
 * @return true if resource is under cseID, false if not
 */
bool checkResourceCseID(char* resourceUri, char* cseID)
{
	int cseIdLen = strlen(cseID);
	int resourceUriLen = strlen(resourceUri);
	if (resourceUriLen <= cseIdLen)
		return false;
	if (resourceUri[cseIdLen] == '/' && strncmp(cseID, resourceUri, cseIdLen) == 0)
	{
		return true;
	}
	return false;
}

bool isAptEnc(oneM2MPrimitive* o2pt, RTNode* target_rtnode, RTNode* sub_rtnode)
{
	cJSON* enc = cJSON_GetObjectItem(sub_rtnode->obj, "enc");
	cJSON* atr = cJSON_GetObjectItem(enc, "atr");
	cJSON* chty = cJSON_GetObjectItem(enc, "chty");

	if (atr)
	{
		cJSON* pjson = NULL;
		cJSON_ArrayForEach(pjson, atr)
		{
			if (!cJSON_GetObjectItem(cJSON_GetObjectItem(o2pt->request_pc, get_resource_key(target_rtnode->ty)), pjson->valuestring))
			{
				return false;
			}
		}
	}

	if (chty && !FC_isAptChty(chty, o2pt->ty))
	{
		logger("UTIL", LOG_LEVEL_DEBUG, "chty is not matched");
		return false;
	}

	return true;
}

bool isValidChildType(ResourceType parent, ResourceType child)
{
	switch (parent)
	{
	case RT_ACP:
		if (child == RT_SUB)
			return true;
		break;
	case RT_AE:
		if (child == RT_CNT || child == RT_SUB || child == RT_ACP || child == RT_GRP || child == RT_TS || child == RT_FCNT)
			return true;
		break;
	case RT_CNT:
		if (child == RT_CIN || child == RT_SUB || child == RT_CNT || child == RT_SMD || child == RT_FCNT || child == RT_TS)
			return true;
		break;
	case RT_TS:
		if (child == RT_TSI || child == RT_SUB)
			return true;
		break;
	case RT_TSI:
		if (child == RT_SUB)
			return true;
		break;
	case RT_CIN:
		if (child == RT_SMD)
			return true;
		break;
	case RT_CSE:
		if (child == RT_ACP || child == RT_AE || child == RT_CNT || child == RT_GRP || child == RT_SUB ||
			child == RT_CSR || child == RT_NOD || child == RT_MGMTOBJ || child == RT_CBA || child == RT_FCNT ||
			// announced resources may be created directly under <CSEBase> (TS-0001 §9.6.3)
			child == RT_AEA || child == RT_CNTA || child == RT_GRPA || child == RT_ACPA || child == RT_TSA || child == RT_FCNTA ||
			child == RT_CSRA)
			return true;
		break;
	case RT_GRP:
		if (child == RT_SUB || child == RT_SMD)
			return true;
		break;
	case RT_NOD:
		if (child == RT_SUB || child == RT_SMD || child == RT_MGMTOBJ || child == RT_ACTR || child == RT_FCNT)
			return true;
		break;
	case RT_CSR:
		if (child == RT_CNT || child == RT_CNTA || child == RT_FCNT || child == RT_GRP || child == RT_GRPA || child == RT_ACP ||
			child == RT_ACPA || child == RT_AE || child == RT_SUB || child == RT_AEA ||
			child == RT_TS || child == RT_TSA || child == RT_FCNTA)
			return true;
		break;
	case RT_SUB:
		break;
	case RT_ACPA:
		if (child == RT_SUB)
			return true;
		break;
	case RT_AEA:
		if (child == RT_SUB || child == RT_CNTA || child == RT_GRPA || child == RT_ACPA || child == RT_TSA || child == RT_FCNTA ||
			child == RT_CNT || child == RT_GRP || child == RT_ACP || child == RT_TS)
			return true;
		break;
	case RT_CNTA:
		if (child == RT_SUB || child == RT_CNTA || child == RT_CINA || child == RT_TSA || child == RT_FCNTA ||
			child == RT_CNT || child == RT_CIN || child == RT_TS)
			return true;
		break;
	case RT_TSA:
		if (child == RT_SUB)
			return true;
		break;
	case RT_CBA:
		if (child == RT_SUB || child == RT_AEA || child == RT_CNTA || child == RT_GRPA ||
			child == RT_ACPA || child == RT_TSA || child == RT_FCNTA ||
			// non-announced children are also tolerated (legacy)
			child == RT_CNT || child == RT_GRP || child == RT_ACP)
			return true;
		break;
	case RT_CSRA:
		if (child == RT_SUB || child == RT_AEA || child == RT_CNTA || child == RT_GRPA ||
			child == RT_ACPA || child == RT_TSA || child == RT_FCNTA ||
			// non-announced children are also tolerated (legacy)
			child == RT_CNT || child == RT_GRP || child == RT_ACP)
			return true;
		break;
	case RT_GRPA:
		if (child == RT_SUB)
			return true;
		break;
	case RT_FCNT:
		if (child == RT_SUB || child == RT_FCNT || child == RT_SMD || child == RT_CNT
			|| child == RT_FCIN || child == RT_FCNT_LA || child == RT_FCNT_OL)
			return true;
		break;
	}
	return false;
}

bool isExpired(RTNode* rtnode)
{
	if (!rtnode)
	{
		return false;
	}
	cJSON* et = cJSON_GetObjectItem(rtnode->obj, "et");
	if (!et || !et->valuestring)
	{
		return false;
	}
	char *now = get_local_time(0);
	int cmp_result = strcmp(now, et->valuestring);
	if (cmp_result > 0)
	{
		logger("UTIL", LOG_LEVEL_INFO, "Resource EXPIRED: now=%s, et=%s, ty=%d, rn=%s",
		       now, et->valuestring, rtnode->ty, rtnode->rn);
		free(now);
		return true;
	}
	logger("UTIL", LOG_LEVEL_DEBUG, "Resource NOT expired: now=%s, et=%s, cmp=%d, ty=%d, rn=%s",
	       now, et->valuestring, cmp_result, rtnode->ty, rtnode->rn);
	free(now);
	return false;
}

bool is_standard_fcnt_attribute(const char *attrName)
{
	if (!attrName) return false;

	const char *common_attrs[] = {
		"rn", "ri", "pi", "ct", "lt", "ty", "acpi", "lbl", "loc",
		"at", "aa", "cr", "et", NULL
	};

	const char *fcnt_attrs[] = {
		"cnd", "or", "oref", "nl", "st", "cs", "_sn", "lnk",
		"fcied", "mni", "mbs", "mia", "cni", "cbs", "daci", "ast",
		"custom_attrs", "org", NULL
	};

	for (int i = 0; common_attrs[i] != NULL; i++) {
		if (strcmp(attrName, common_attrs[i]) == 0) return true;
	}

	for (int i = 0; fcnt_attrs[i] != NULL; i++) {
		if (strcmp(attrName, fcnt_attrs[i]) == 0) return true;
	}

	return false;
}

cJSON *extract_custom_attributes(cJSON *fcnt)
{
	if (!fcnt) return NULL;

	cJSON *customAttrs = cJSON_CreateObject();
	cJSON *item = NULL;

	cJSON_ArrayForEach(item, fcnt) {
		if (item->string && !is_standard_fcnt_attribute(item->string)) {
			cJSON_AddItemToObject(customAttrs, item->string, cJSON_Duplicate(item, 1));
		}
	}

	if (cJSON_GetArraySize(customAttrs) == 0) {
		cJSON_Delete(customAttrs);
		return NULL;
	}

	return customAttrs;
}

int validate_shortname_cnd(const char *shortname, const char *cnd, char **error_msg) {
	if (!cnd) return RSC_OK;
	if (!shortname) return RSC_OK;
	if (sdt_find_by_type_and_cnd(shortname, cnd)) return RSC_OK;

	SDTDef *def = sdt_find_by_type(shortname);
	if (!def) {
		*error_msg = "Unknown FlexContainer type";
		return RSC_BAD_REQUEST;
	}

	if (def->cnd && strlen(def->cnd) > 0) {
		if (strcmp(def->cnd, cnd) != 0) {
			if (!sdt_find_by_cnd(cnd)) {
				*error_msg = "Schema not found for containerDefinition";
				return RSC_SPECIALIZATION_SCHEMA_NOT_FOUND;
			}
			*error_msg = "Mismatch between shortname and containerDefinition";
			return RSC_BAD_REQUEST;
		}
	}

	return RSC_OK;
}

int validate_custom_attributes(const char *shortname, cJSON *customAttrs, const char *cnd, char **error_msg)
{
	if (!customAttrs || cJSON_GetArraySize(customAttrs) == 0) {
		return RSC_OK;
	}

	if (!cnd) {
		if (error_msg) {
			*error_msg = "containerDefinition (cnd) is required when custom attributes are present";
		}
		return RSC_BAD_REQUEST;
	}

	cJSON *item = NULL;
	cJSON_ArrayForEach(item, customAttrs) {
		if (!item->string) {
			if (error_msg) *error_msg = "Custom attribute without name";
			return RSC_BAD_REQUEST;
		}

		if (strncmp(item->string, "m2m:", 4) == 0) {
			if (error_msg) *error_msg = "Custom attributes cannot use 'm2m:' prefix";
			return RSC_BAD_REQUEST;
		}

		if (item->type != cJSON_String && item->type != cJSON_Number &&
			item->type != cJSON_True && item->type != cJSON_False &&
			item->type != cJSON_Array && item->type != cJSON_Object &&
			item->type != cJSON_NULL) {
			if (error_msg) *error_msg = "Custom attribute has invalid type";
			return RSC_BAD_REQUEST;
		}
	}

	return RSC_OK;
}

int validate_fcnt(oneM2MPrimitive *o2pt, cJSON *fcnt, Operation op, cJSON *stored)
{
	cJSON *pjson = NULL;
	if (!fcnt)
	{
		if (o2pt->rvi >= 3)
			return handle_error(o2pt, RSC_CONTENTS_UNACCEPTABLE, "insufficient mandatory attribute(s)");
		else
			return handle_error(o2pt, RSC_BAD_REQUEST, "insufficient mandatory attribute(s)");
	}

	pjson = cJSON_GetObjectItem(fcnt, "rn");
	if (pjson)
	{
		if (!strcmp(pjson->valuestring, "la") || !strcmp(pjson->valuestring, "ol"))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `rn` is invalid");
		}

		if (!strcmp(pjson->valuestring, "latest") || !strcmp(pjson->valuestring, "oldest"))
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `rn` is invalid");
		}
	}

	pjson = cJSON_GetObjectItem(fcnt, "acpi");
	if (pjson)
	{
		if (op == OP_UPDATE && cJSON_GetArraySize(fcnt) > 1)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `acpi` shall be the only attribute in an UPDATE request");
		}
		int result = validate_acpi(o2pt, pjson, op);
		if (result != RSC_OK)
			return result;
	}

	pjson = cJSON_GetObjectItem(fcnt, "cnd");
	if (pjson && pjson->type == cJSON_String)
	{
		if (strlen(pjson->valuestring) == 0)
		{
			handle_error(o2pt, RSC_BAD_REQUEST, "attribute `cnd` cannot be empty");
			return RSC_BAD_REQUEST;
		}
	}

	// Validate fcied, mni, mbs, mia attributes for FCIN support (only for RVI >= 4)
	cJSON *fcied = cJSON_GetObjectItem(fcnt, "fcied");
	cJSON *mni = cJSON_GetObjectItem(fcnt, "mni");
	cJSON *mbs = cJSON_GetObjectItem(fcnt, "mbs");
	cJSON *mia = cJSON_GetObjectItem(fcnt, "mia");
	cJSON *cni = cJSON_GetObjectItem(fcnt, "cni");
	cJSON *cbs = cJSON_GetObjectItem(fcnt, "cbs");

	// RVI < 4: Reject FCIN attributes
	if (o2pt->rvi < RVI_4)
	{
		if (fcied || mni || mbs || mia || cni || cbs)
		{
			return handle_error(o2pt, RSC_BAD_REQUEST, "fcied, mni, mbs, mia, cni, cbs are only supported in RVI 4 or higher");
		}
	}
	// RVI >= 4: Validate FCIN attributes
	else
	{
		if (op == OP_CREATE)
		{
			if ((mni || mbs || mia) && (!fcied || cJSON_IsNull(fcied)))
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "mni, mbs, or mia requires fcied attribute");
			}
		}

		// Validate mni
		if (mni)
		{
			if (mni->valueint < 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `mni` is invalid");
			}
			if (fcied && !cJSON_IsNull(fcied) && mni->valueint == 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "mni cannot be 0 when fcied is present");
			}
		}

		// Validate mbs
		if (mbs)
		{
			if (mbs->valueint < 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `mbs` is invalid");
			}
			if (fcied && !cJSON_IsNull(fcied) && mbs->valueint == 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "mbs cannot be 0 when fcied is present");
			}
		}

		// Validate mia
		if (mia)
		{
			if (mia->valueint < 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "attribute `mia` is invalid");
			}
			if (fcied && !cJSON_IsNull(fcied) && mia->valueint == 0)
			{
				return handle_error(o2pt, RSC_BAD_REQUEST, "mia cannot be 0 when fcied is present");
			}
		}
	}

	if (validate_aa(o2pt, fcnt, RT_FCNT, stored) != RSC_OK)
		return o2pt->rsc;

	return RSC_OK;
}

int calculate_content_size(cJSON *customAttrs)
{
	if (!customAttrs || cJSON_GetArraySize(customAttrs) == 0) {
		return 0;
	}

	char *json_str = cJSON_PrintUnformatted(customAttrs);
	if (!json_str) {
		return 0;
	}

	int size = strlen(json_str);
	free(json_str);

	return size;
}

void increment_parent_statetag(RTNode *parent_rtnode)
{
	if (!parent_rtnode || parent_rtnode->ty != RT_FCNT) {
		return;
	}

	cJSON *st_obj = cJSON_GetObjectItem(parent_rtnode->obj, "st");
	if (st_obj && cJSON_IsNumber(st_obj)) {
		int current_st = st_obj->valueint;
		cJSON_SetNumberValue(st_obj, current_st + 1);

		cJSON *update_obj = cJSON_CreateObject();
		cJSON_AddNumberToObject(update_obj, "st", current_st + 1);
		char *lt = get_local_time(0);
		cJSON_AddStringToObject(update_obj, "lt", lt);
		free(lt);

		char *ri = get_ri_rtnode(parent_rtnode);
		if (ri) {
			db_update_resource(update_obj, ri, RT_FCNT);
		}

		cJSON_Delete(update_obj);
	}
}
// FlexContainerInstance (Release 4) functions

int add_flexcontainer_instance(RTNode *fcnt_rtnode, oneM2MPrimitive *o2pt, bool is_create)
{
	if (!fcnt_rtnode || fcnt_rtnode->ty != RT_FCNT || o2pt->rvi < RVI_4)
	{
		return -1;
	}

	cJSON *fcnt = fcnt_rtnode->obj;
	cJSON *st_obj = cJSON_GetObjectItem(fcnt, "st");
	if (!st_obj)
	{
		return -1;
	}

	cJSON *fcin = cJSON_CreateObject();

	// Generate resource name: {fcnt_rn}_{st}
	int rn_len = snprintf(NULL, 0, "%s_%d", fcnt_rtnode->rn, st_obj->valueint) + 1;
	char *rn_buf = malloc(rn_len);
	if (!rn_buf)
	{
		cJSON_Delete(fcin);
		return -1;
	}
	snprintf(rn_buf, rn_len, "%s_%d", fcnt_rtnode->rn, st_obj->valueint);
	cJSON_AddStringToObject(fcin, "rn", rn_buf);

	// Copy label attribute if present
	cJSON *lbl = cJSON_GetObjectItem(fcnt, "lbl");
	if (lbl)
	{
		cJSON_AddItemToObject(fcin, "lbl", cJSON_Duplicate(lbl, 1));
	}

	cJSON *fcied = cJSON_GetObjectItem(fcnt, "fcied");
	if (fcied)
	{
		cJSON_AddItemToObject(fcin, "fcied", cJSON_Duplicate(fcied, 1));
	}

	// Copy location attribute if present
	cJSON *loc = cJSON_GetObjectItem(fcnt, "loc");
	if (loc)
	{
		cJSON_AddItemToObject(fcin, "loc", cJSON_Duplicate(loc, 1));
	}

	// Copy custom attributes from parent FCNT
	cJSON *customAttrs = extract_custom_attributes(fcnt);
	if (customAttrs)
	{
		cJSON *item = NULL;
		cJSON_ArrayForEach(item, customAttrs)
		{
			if (item->string)
			{
				cJSON_AddItemToObject(fcin, item->string, cJSON_Duplicate(item, 1));
			}
		}
		cJSON_Delete(customAttrs);
	}

	// Set stateTag: CREATE=0, UPDATE=parent's stateTag
	cJSON_AddNumberToObject(fcin, "st", is_create ? 0 : st_obj->valueint);

	// Set contentSize to match parent FCNT's current contentSize
	cJSON *cs_obj = cJSON_GetObjectItem(fcnt, "cs");
	if (cs_obj && cJSON_IsNumber(cs_obj))
	{
		cJSON_AddNumberToObject(fcin, "cs", cs_obj->valueint);
	}
	else
	{
		cJSON_AddNumberToObject(fcin, "cs", 0);
	}

	cJSON_AddStringToObject(fcin, "org", o2pt->fr ? o2pt->fr : "");

	// Add general attributes (ri, pi, ct, ty, etc.)
	add_general_attribute(fcin, fcnt_rtnode, RT_FCIN);

	cJSON_DeleteItemFromObject(fcin, "lt");

	// Handle maxInstanceAge (mia) for expirationTime
	cJSON *mia = cJSON_GetObjectItem(fcnt, "mia");
	if (mia && cJSON_IsNumber(mia) && mia->valueint > 0)
	{
		char *et_str = get_local_time(-(mia->valueint));
		if (et_str)
		{
			cJSON_DeleteItemFromObject(fcin, "et");
			cJSON_AddStringToObject(fcin, "et", et_str);
			free(et_str);
		}
	}
	else
	{
		// Use parent FCNT's expirationTime if mia is not set
		cJSON *fcnt_et = cJSON_GetObjectItem(fcnt, "et");
		if (fcnt_et && cJSON_IsString(fcnt_et))
		{
			cJSON_DeleteItemFromObject(fcin, "et");
			cJSON_AddStringToObject(fcin, "et", fcnt_et->valuestring);
		}
	}

	// Generate URI for FCIN
	size_t fci_uri_len = strlen(fcnt_rtnode->uri) + strlen(rn_buf) + 2;
	char *fci_uri = malloc(fci_uri_len);
	if (!fci_uri)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "Failed to allocate memory for FCIN URI");
		cJSON_Delete(fcin);
		free(rn_buf);
		return -1;
	}
	snprintf(fci_uri, fci_uri_len, "%s/%s", fcnt_rtnode->uri, rn_buf);
	free(rn_buf);

	int result = db_store_resource(fcin, fci_uri);
	if (result != 1)
	{
		logger("UTIL", LOG_LEVEL_ERROR, "Failed to store FCIN in database");
		cJSON_Delete(fcin);
		free(fci_uri);
		return -1;
	}

	RTNode *fci_rtnode = create_rtnode(fcin, RT_FCIN);
	fci_rtnode->uri = fci_uri;
	add_child_resource_tree(fcnt_rtnode, fci_rtnode);

	customAttrs = extract_custom_attributes(fcin);
	if (customAttrs)
	{
		cJSON *ri_obj = cJSON_GetObjectItem(fcin, "ri");
		db_store_fcnt_custom_attributes(ri_obj->valuestring, customAttrs);
		cJSON_Delete(customAttrs);
	}

	return 0;
}

int cleanup_fcnt_instances(RTNode *fcnt_rtnode, bool keep_latest)
{
	if (!fcnt_rtnode || fcnt_rtnode->ty != RT_FCNT)
	{
		return -1;
	}

	logger("UTIL", LOG_LEVEL_DEBUG, "Cleaning up FCNT instances: keep_latest=%d", keep_latest);

	// If keep_latest, first find the FCIN with highest st (stateTag) in the in-memory tree
	RTNode *latest = NULL;
	int max_st = -1;

	if (keep_latest)
	{
		RTNode *child = fcnt_rtnode->child;
		while (child)
		{
			if (child->ty == RT_FCIN)
			{
				cJSON *st_obj = cJSON_GetObjectItem(child->obj, "st");
				if (st_obj && cJSON_IsNumber(st_obj))
				{
					if (st_obj->valueint > max_st)
					{
						max_st = st_obj->valueint;
						latest = child;
					}
				}
			}
			child = child->sibling_right;
		}
	}

	// Delete FCIN children from both DB and in-memory tree
	RTNode *child = fcnt_rtnode->child;
	while (child)
	{
		RTNode *next = child->sibling_right;

		if (child->ty == RT_FCIN && (!keep_latest || child != latest))
		{
			db_delete_onem2m_resource(child);
			free_rtnode(child);
		}

		child = next;
	}

	logger("UTIL", LOG_LEVEL_DEBUG, "Cleanup completed");
	return 0;
}
