#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include "onem2m.h"
#include "dbmanager.h"
#include "logger.h"
#include "jsonparser.h"
#include "util.h"
#include "config.h"

#include <libpq-fe.h>

// Forward declaration for compatibility
typedef struct sqlite3_stmt sqlite3_stmt;

// PostgreSQL connection and guard for multi-thread access
static PGconn *pg_conn = NULL;
static pthread_mutex_t pg_conn_lock;
static pthread_mutexattr_t pg_conn_lock_attr;
static int pg_lock_initialized = 0;
static int pg_tx_depth = 0;
static pthread_t pg_tx_owner;
static int pg_tx_owner_valid = 0;
static char pg_conninfo[256] = {0};

static void pg_lock(void)
{
    if (pg_lock_initialized)
        pthread_mutex_lock(&pg_conn_lock);
}

static void pg_unlock(void)
{
    if (pg_lock_initialized)
        pthread_mutex_unlock(&pg_conn_lock);
}

// Get or create a PG connection (caller should hold lock if needed)
static PGconn *get_pg_conn(void)
{
    if (pg_conn && PQstatus(pg_conn) == CONNECTION_OK)
    {
        return pg_conn;
    }

    if (pg_conn)
    {
        PQfinish(pg_conn);
        pg_conn = NULL;
    }

    pg_conn = PQconnectdb(pg_conninfo);
    if (PQstatus(pg_conn) != CONNECTION_OK)
    {
        logger("DB", LOG_LEVEL_ERROR, "PostgreSQL connection failed: %s", PQerrorMessage(pg_conn));
        PQfinish(pg_conn);
        pg_conn = NULL;
        return NULL;
    }

    return pg_conn;
}

int db_begin_tx()
{
    if (pg_tx_owner_valid && pthread_equal(pg_tx_owner, pthread_self())) {
        pg_tx_depth++;
        return 1;
    }

    pg_lock();
    if (pg_tx_depth != 0) {
        logger("DB", LOG_LEVEL_ERROR, "Transaction owner mismatch");
        pg_unlock();
        return 0;
    }

    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    PGresult *res = PQexec(conn, "BEGIN");
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to begin transaction: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return 0;
    }
    PQclear(res);
    pg_tx_owner = pthread_self();
    pg_tx_owner_valid = 1;
    pg_tx_depth = 1;
    return 1;
}

int db_commit_tx()
{
    if (!pg_tx_owner_valid || !pthread_equal(pg_tx_owner, pthread_self())) {
        logger("DB", LOG_LEVEL_ERROR, "Commit without transaction ownership");
        return 0;
    }
    if (pg_tx_depth == 0) {
        return 0;
    }
    pg_tx_depth--;
    if (pg_tx_depth == 0 && pg_conn) {
        PGresult *res = PQexec(pg_conn, "COMMIT");
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to commit transaction: %s", PQerrorMessage(pg_conn));
            PQclear(res);
            return 0;
        }
        PQclear(res);
        pg_tx_owner_valid = 0;
        pg_unlock();
    }
    return 1;
}

int db_rollback_tx()
{
    if (!pg_tx_owner_valid || !pthread_equal(pg_tx_owner, pthread_self())) {
        logger("DB", LOG_LEVEL_ERROR, "Rollback without transaction ownership");
        return 0;
    }
    if (pg_tx_depth == 0 || !pg_conn) {
        pg_tx_depth = 0;
        pg_tx_owner_valid = 0;
        pg_unlock();
        return 0;
    }
    pg_tx_depth = 0;
    PGresult *res = PQexec(pg_conn, "ROLLBACK");
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to rollback transaction: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        return 0;
    }
    PQclear(res);
    pg_tx_owner_valid = 0;
    pg_unlock();
    return 1;
}

extern cJSON *ATTRIBUTES;
extern ResourceTree *rt;

/* Debug helper functions for cJSON */
void debug_print_cjson(const char *label, cJSON *json) {
    if (!json) {
        logger("DEBUG", LOG_LEVEL_DEBUG, "%s: NULL", label);
        return;
    }
    
    char *json_string = cJSON_Print(json);
    if (json_string) {
        logger("DEBUG", LOG_LEVEL_DEBUG, "%s: %s", label, json_string);
        free(json_string);
    } else {
        logger("DEBUG", LOG_LEVEL_DEBUG, "%s: Failed to print JSON", label);
    }
}

void debug_print_cjson_type_and_value(const char *label, cJSON *json) {
    if (!json) {
        logger("DEBUG", LOG_LEVEL_DEBUG, "%s: NULL", label);
        return;
    }
    
    switch (json->type) {
        case cJSON_String:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: STRING = '%s'", label, json->valuestring ? json->valuestring : "NULL");
            break;
        case cJSON_Number:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: NUMBER = %d (double: %.2f)", label, json->valueint, json->valuedouble);
            break;
        case cJSON_True:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: TRUE", label);
            break;
        case cJSON_False:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: FALSE", label);
            break;
        case cJSON_NULL:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: NULL_VALUE", label);
            break;
        case cJSON_Array:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: ARRAY (size: %d)", label, cJSON_GetArraySize(json));
            break;
        case cJSON_Object:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: OBJECT", label);
            break;
        default:
            logger("DEBUG", LOG_LEVEL_DEBUG, "%s: UNKNOWN_TYPE (%d)", label, json->type);
            break;
    }
}

/* Table definition structure */
typedef struct {
    const char *name;
    const char *sql;
} table_def_t;

#define ID_COLUMN_TYPE "SERIAL PRIMARY KEY"

/* Static table definitions for PostgreSQL */
#if PG_SCHEMA_TYPE == PG_SCHEMA_VARCHAR
// VARCHAR-based schema
static const table_def_t table_definitions[] = {
    {"general", 
     "CREATE TABLE IF NOT EXISTS general ( id " ID_COLUMN_TYPE ", "
     "rn VARCHAR(255), ri VARCHAR(40), pi VARCHAR(40), ct VARCHAR(30), et VARCHAR(30), lt VARCHAR(30), "
     "uri VARCHAR(255), acpi VARCHAR(255), lbl VARCHAR(255), ty INT, memberOf VARCHAR(255) );"
    },
    {"csr", 
     "CREATE TABLE IF NOT EXISTS csr ( id INTEGER, "
     "cst INT, poa VARCHAR(200), cb VARCHAR(200), csi VARCHAR(200), mei VARCHAR(45), "
     "tri VARCHAR(45), rr INT, nl VARCHAR(45), srv VARCHAR(45), dcse VARCHAR(200), csz VARCHAR(100), "
     "spi VARCHAR(45), "
     "at VARCHAR(200), aa VARCHAR(100), "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"ae", 
     "CREATE TABLE IF NOT EXISTS ae ( id INTEGER, "
     "api VARCHAR(45), aei VARCHAR(200), rr INT, poa VARCHAR(255), apn VARCHAR(100), srv VARCHAR(45), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cnt", 
     "CREATE TABLE IF NOT EXISTS cnt ( id INTEGER, "
     "cr VARCHAR(40), mni INT, mbs INT, mia INT, st INT, cni INT, cbs INT, li VARCHAR(45), oref VARCHAR(45), disr VARCHAR(45), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cin", 
     "CREATE TABLE IF NOT EXISTS cin ( id INTEGER, "
     "cs INT, cr VARCHAR(45), cnf VARCHAR(45), oref VARCHAR(45), con TEXT, st INT, at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"acp", 
     "CREATE TABLE IF NOT EXISTS acp ( id INTEGER, pv VARCHAR(255), pvs VARCHAR(100), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"sub", 
     "CREATE TABLE IF NOT EXISTS sub ( id INTEGER, "
     "enc VARCHAR(45), exc INT, nu VARCHAR(200), gpi VARCHAR(45), nfu VARCHAR(45), bn VARCHAR(45), rl VARCHAR(45), "
     "sur VARCHAR(200), nct VARCHAR(45), net VARCHAR(45), cr VARCHAR(45), su VARCHAR(45), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"grp", 
     "CREATE TABLE IF NOT EXISTS grp ( id INTEGER, "
     "cr VARCHAR(45), mt INT, cnm INT, mnm INT, mid TEXT, macp TEXT, mtv INT, csy INT, gn VARCHAR(30), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cb", 
     "CREATE TABLE IF NOT EXISTS cb ( id INTEGER, "
     "cst INT, csi VARCHAR(45), srt VARCHAR(100), poa VARCHAR(200), nl VARCHAR(45), ncp VARCHAR(45), srv VARCHAR(45), rr INT, at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "spi VARCHAR(45), "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"acpA",
     "CREATE TABLE IF NOT EXISTS acpA ( id INTEGER, "
     "lnk VARCHAR(100), pv VARCHAR(255), pvs VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cbA",
     "CREATE TABLE IF NOT EXISTS cbA ( id INTEGER, "
     "cst INT, lnk VARCHAR(100), csi VARCHAR(45), srt VARCHAR(100), poa VARCHAR(200), nl VARCHAR(45), ncp VARCHAR(45), srv VARCHAR(45), rr INT, "
     "at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"csrA",
     "CREATE TABLE IF NOT EXISTS csrA ( id INTEGER, "
     "cst INT, lnk VARCHAR(100), poa VARCHAR(200), cb VARCHAR(200), csi VARCHAR(200), mei VARCHAR(45), "
     "tri VARCHAR(45), rr INT, nl VARCHAR(45), csz VARCHAR(100), srv VARCHAR(45), dcse VARCHAR(200), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"aeA", 
     "CREATE TABLE IF NOT EXISTS aeA ( id INTEGER, "
     "api VARCHAR(45), lnk VARCHAR(100), aei VARCHAR(200), rr INT, poa VARCHAR(255), apn VARCHAR(100), srv VARCHAR(45), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cntA",
     "CREATE TABLE IF NOT EXISTS cntA ( id INTEGER, "
     "lnk VARCHAR(100), cr VARCHAR(45), mni INT, mbs INT, st INT, cni INT, cbs INT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"grpA",
     "CREATE TABLE IF NOT EXISTS grpA ( id INTEGER, "
     "lnk VARCHAR(100), cr VARCHAR(45), mt INT, cnm INT, mnm INT, mid TEXT, macp TEXT, mtv INT, csy INT, gn VARCHAR(30), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cinA",
     "CREATE TABLE IF NOT EXISTS cinA ( id INTEGER, "
     "lnk VARCHAR(100), cs INT, cr VARCHAR(45), cnf VARCHAR(45), st VARCHAR(45), con TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcntA",
     "CREATE TABLE IF NOT EXISTS fcntA ( id INTEGER, "
     "lnk VARCHAR(100), cnd VARCHAR(255), oref VARCHAR(100), nl VARCHAR(45), cr VARCHAR(45), ast INT, "
     "st INT, cs INT, fcied INT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "custom_attrs TEXT, loc TEXT, daci VARCHAR(200), "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"tsA",
     "CREATE TABLE IF NOT EXISTS tsA ( id INTEGER, "
     "lnk VARCHAR(100), cr VARCHAR(45), mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "pei INT, peid INT, mdd INT, mdn INT, mdt INT, cnf VARCHAR(45), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcnt",
     "CREATE TABLE IF NOT EXISTS fcnt ( id INTEGER, "
     "cnd VARCHAR(255), oref VARCHAR(100), nl VARCHAR(45), cr VARCHAR(45), at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "st INT, cs INT, fcied INT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "custom_attrs JSONB, loc TEXT, daci VARCHAR(200), "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcin",
     "CREATE TABLE IF NOT EXISTS fcin ( id INTEGER, "
     "cs INT, st INT, org VARCHAR(200), loc TEXT, at VARCHAR(200), aa VARCHAR(100), ast INT, custom_attrs JSONB, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"ts",
     "CREATE TABLE IF NOT EXISTS ts ( id INTEGER, "
     "cr VARCHAR(45), mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "pei INT, peid INT, "
     "mdd INT, mdn INT, mdt INT, mdc INT, mdlt TEXT, cnf VARCHAR(45), "
     "at VARCHAR(200), aa VARCHAR(100), ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"tsi",
     "CREATE TABLE IF NOT EXISTS tsi ( id INTEGER, "
     "dgt TEXT, con TEXT, snr INT, cs INT, vrq INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    }
};

#elif PG_SCHEMA_TYPE == PG_SCHEMA_TEXT
// TEXT-based schema
static const table_def_t table_definitions[] = {
    {"general", 
     "CREATE TABLE IF NOT EXISTS general ( id " ID_COLUMN_TYPE ", "
     "rn TEXT, ri TEXT, pi TEXT, ct TEXT, et TEXT, lt TEXT, "
     "uri TEXT, acpi TEXT, lbl TEXT, ty INT, memberOf TEXT );"
    },
    {"csr", 
     "CREATE TABLE IF NOT EXISTS csr ( id INTEGER, "
     "cst INT, poa TEXT, cb TEXT, csi TEXT, mei TEXT, "
     "tri TEXT, rr INT, nl TEXT, srv TEXT, dcse TEXT, csz TEXT, "
     "spi TEXT, "
     "at TEXT, aa TEXT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"ae", 
     "CREATE TABLE IF NOT EXISTS ae ( id INTEGER, "
     "api TEXT, aei TEXT, rr INT, poa TEXT, apn TEXT, srv TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cnt", 
     "CREATE TABLE IF NOT EXISTS cnt ( id INTEGER, "
     "cr TEXT, mni INT, mbs INT, mia INT, st INT, cni INT, cbs INT, li TEXT, oref TEXT, disr TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cin", 
     "CREATE TABLE IF NOT EXISTS cin ( id INTEGER, "
     "cs INT, cr TEXT, cnf TEXT, oref TEXT, con TEXT, st INT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"acp", 
     "CREATE TABLE IF NOT EXISTS acp ( id INTEGER, pv TEXT, pvs TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"sub", 
     "CREATE TABLE IF NOT EXISTS sub ( id INTEGER, "
     "enc TEXT, exc INT, nu TEXT, gpi TEXT, nfu TEXT, bn TEXT, rl TEXT, "
     "sur TEXT, nct TEXT, net TEXT, cr TEXT, su TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"grp", 
     "CREATE TABLE IF NOT EXISTS grp ( id INTEGER, "
     "cr TEXT, mt INT, cnm INT, mnm INT, mid TEXT, macp TEXT, mtv INT, csy INT, gn TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cb", 
     "CREATE TABLE IF NOT EXISTS cb ( id INTEGER, "
     "cst INT, csi TEXT, srt TEXT, poa TEXT, nl TEXT, ncp TEXT, srv TEXT, rr INT, at TEXT, aa TEXT, ast INT, "
     "spi TEXT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"acpA",
     "CREATE TABLE IF NOT EXISTS acpA ( id INTEGER, "
     "lnk TEXT, pv TEXT, pvs TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cbA",
     "CREATE TABLE IF NOT EXISTS cbA ( id INTEGER, "
     "cst INT, lnk TEXT, csi TEXT, srt TEXT, poa TEXT, nl TEXT, ncp TEXT, srv TEXT, rr INT, "
     "at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"csrA",
     "CREATE TABLE IF NOT EXISTS csrA ( id INTEGER, "
     "cst INT, lnk TEXT, poa TEXT, cb TEXT, csi TEXT, mei TEXT, "
     "tri TEXT, rr INT, nl TEXT, csz TEXT, srv TEXT, dcse TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"aeA", 
     "CREATE TABLE IF NOT EXISTS aeA ( id INTEGER, "
     "api TEXT, lnk TEXT, aei TEXT, rr INT, poa TEXT, apn TEXT, srv TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cntA",
     "CREATE TABLE IF NOT EXISTS cntA ( id INTEGER, "
     "lnk TEXT, cr TEXT, mni INT, mbs INT, st INT, cni INT, cbs INT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"grpA",
     "CREATE TABLE IF NOT EXISTS grpA ( id INTEGER, "
     "lnk TEXT, cr TEXT, mt INT, cnm INT, mnm INT, mid TEXT, macp TEXT, mtv INT, csy INT, gn TEXT, at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"cinA",
     "CREATE TABLE IF NOT EXISTS cinA ( id INTEGER, "
     "lnk TEXT, cs INT, cr TEXT, cnf TEXT, st TEXT, con TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcntA",
     "CREATE TABLE IF NOT EXISTS fcntA ( id INTEGER, "
     "lnk TEXT, cnd TEXT, oref TEXT, nl TEXT, cr TEXT, ast INT, "
     "st INT, cs INT, fcied INT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "custom_attrs JSONB, loc TEXT, daci TEXT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"tsA",
     "CREATE TABLE IF NOT EXISTS tsA ( id INTEGER, "
     "lnk TEXT, cr TEXT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "pei INT, peid INT, mdd INT, mdn INT, mdt INT, cnf TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcnt",
     "CREATE TABLE IF NOT EXISTS fcnt ( id INTEGER, "
     "cnd TEXT, oref TEXT, nl TEXT, cr TEXT, at TEXT, aa TEXT, ast INT, "
     "st INT, cs INT, fcied INT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "custom_attrs JSONB, loc TEXT, daci TEXT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"fcin",
     "CREATE TABLE IF NOT EXISTS fcin ( id INTEGER, "
     "cs INT, st INT, org TEXT, loc TEXT, at TEXT, aa TEXT, ast INT, custom_attrs JSONB, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"ts",
     "CREATE TABLE IF NOT EXISTS ts ( id INTEGER, "
     "cr TEXT, mni INT, mbs INT, mia INT, cni INT, cbs INT, "
     "pei INT, peid INT, "
     "mdd INT, mdn INT, mdt INT, mdc INT, mdlt TEXT, cnf TEXT, "
     "at TEXT, aa TEXT, ast INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    },
    {"tsi",
     "CREATE TABLE IF NOT EXISTS tsi ( id INTEGER, "
     "dgt TEXT, con TEXT, snr INT, cs INT, vrq INT, "
     "CONSTRAINT fk_id FOREIGN KEY (id) REFERENCES general(id) ON DELETE CASCADE );"
    }
};


#else
#error "PG_SCHEMA_TYPE must be either PG_SCHEMA_VARCHAR or PG_SCHEMA_TEXT"
#endif

#define TABLE_COUNT (sizeof(table_definitions) / sizeof(table_def_t))

typedef struct {
    const char *name;
    const char *sql;
} index_def_t;

static const index_def_t index_definitions[] = {
    {"idx_cin_id", "CREATE INDEX IF NOT EXISTS idx_cin_id ON cin(id DESC);"},
    // Add more indexes as needed for performance optimization
};
#define INDEX_COUNT (sizeof(index_definitions) / sizeof(index_def_t))
/* Helper function to execute SQL and handle errors for PostgreSQL */
static int execute_sql_with_error_handling(const char *sql, const char *context)
{
    PGconn *conn = get_pg_conn();
    if (!conn)
        return 0;

    PGresult *res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK)
    {
        logger("DB", LOG_LEVEL_ERROR, "%s error: %s", context, PQerrorMessage(conn));
        PQclear(res);
        return 0;
    }
    PQclear(res);
    return 1;
}

static int create_index(const index_def_t *index_def) {
    if (!execute_sql_with_error_handling(index_def->sql, index_def->name)) {
        return 0;
    }
    return 1;
}

/* Helper function to create a single table for PostgreSQL */
static int create_table(const table_def_t *table_def)
{
    if (!execute_sql_with_error_handling(table_def->sql, table_def->name)) {
        return 0;
    }
    return 1;
}

/* DB init */
int init_dbp()
{
    if (!pg_lock_initialized) {
        pthread_mutexattr_init(&pg_conn_lock_attr);
        pthread_mutexattr_settype(&pg_conn_lock_attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&pg_conn_lock, &pg_conn_lock_attr);
        pg_lock_initialized = 1;
    }

    pg_lock();
    snprintf(pg_conninfo, sizeof(pg_conninfo), "host=%s port=%d user=%s password=%s dbname=%s",
             PG_HOST, PG_PORT, PG_USER, PG_PASSWORD, PG_DBNAME);

    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }
    logger("DB", LOG_LEVEL_INFO, "PostgreSQL connected successfully.");

    // Begin transaction
    if (!execute_sql_with_error_handling("BEGIN", "Begin Transaction")) {
        pg_unlock();
        return 0;
    }

    // Create all tables
    for (size_t i = 0; i < TABLE_COUNT; i++) {
        if (!create_table(&table_definitions[i])) {
            PQexec(conn, "ROLLBACK");
            PQfinish(conn);
            pg_conn = NULL;
            pg_unlock();
            return 0;
        }
    }

    // Create all indexes
    for (size_t i = 0; i < INDEX_COUNT; i++) {
        if (!create_index(&index_definitions[i])) {
            PQexec(conn, "ROLLBACK");
            PQfinish(conn);
            pg_conn = NULL;
            pg_unlock();
            return 0;
        }
    }

    // Commit transaction
    if (!execute_sql_with_error_handling("COMMIT", "Commit Transaction")) {
        PQexec(conn, "ROLLBACK");
        PQfinish(conn);
        pg_conn = NULL;
        pg_unlock();
        return 0;
    }

    pg_unlock();
    return 1;
}

int close_dbp()
{
    pg_lock();
    if (pg_conn) {
        PQfinish(pg_conn);
        pg_conn = NULL;
    }
    pg_unlock();
    return 1;
}

#ifdef UPPERTESTER
int db_reset_all()
{
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    // FK cascade removes rows from every child table; RESTART IDENTITY resets ids.
    PGresult *res = PQexec(conn, "TRUNCATE TABLE general RESTART IDENTITY CASCADE;");
    int ok = (PQresultStatus(res) == PGRES_COMMAND_OK);
    if (!ok)
        logger("DB", LOG_LEVEL_ERROR, "db_reset_all failed: %s", PQerrorMessage(conn));
    PQclear(res);
    pg_unlock();

    if (ok)
        logger("DB", LOG_LEVEL_INFO, "db_reset_all: all resources deleted");
    return ok ? 1 : 0;
}
#endif

char *get_table_name(ResourceType ty)
{
    char *tableName = NULL;
    switch (ty)
    {
    case RT_CSE:
        tableName = "cb";
        break;
    case RT_AE:
        tableName = "ae";
        break;
    case RT_CNT:
        tableName = "cnt";
        break;
    case RT_CIN:
        tableName = "cin";
        break;
    case RT_ACP:
        tableName = "acp";
        break;
    case RT_GRP:
        tableName = "grp";
        break;
    case RT_SUB:
        tableName = "sub";
        break;
    case RT_CSR:
        tableName = "csr";
        break;
    case RT_ACPA:
        tableName = "acpA";
        break;
    case RT_AEA:
        tableName = "aeA";
        break;
    case RT_CBA:
        tableName = "cbA";
        break;
    case RT_CSRA:
        tableName = "csrA";
        break;
    case RT_CNTA:
        tableName = "cntA";
        break;
    case RT_GRPA:
        tableName = "grpA";
        break;
    case RT_FCNTA:
        tableName = "fcntA";
        break;
    case RT_TSA:
        tableName = "tsA";
        break;
    case RT_CINA:
        tableName = "cinA";
        break;
    case RT_FCNT:
        tableName = "fcnt";
        break;
    case RT_FCIN:
        tableName = "fcin";
        break;
    case RT_TS:
        tableName = "ts";
        break;
    case RT_TSI:
        tableName = "tsi";
        break;
    }
    return tableName;
}

/**
 * @brief Get resource from db by uri
 * @param uri Resource URI
 * @param ty Resource type
 * @return cJSON* Resource object or NULL
 */
cJSON *db_get_resource_by_uri(char *uri, ResourceType ty)
{
    char sql[1024];
    cJSON *resource = NULL;
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }

    char *table_name = get_table_name(ty);
    if (!table_name) {
        logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", ty);
        pg_unlock();
        return NULL;
    }

    sprintf(sql, "SELECT * FROM general, %s WHERE general.uri='%s' and %s.id=general.id;",
            table_name, uri, table_name);

    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Query failed: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    if (PQntuples(res) == 0) {
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    resource = cJSON_CreateObject();
    int cols = PQnfields(res);
    char *colname = NULL;
    cJSON *arr = NULL;

    for (int col = 0; col < cols; col++) {
        colname = PQfname(res, col);
        char *value = PQgetvalue(res, 0, col);

        if (strcmp(colname, "id") == 0)
            continue;

        if (value && strlen(value) > 0) {
            // Try to parse as JSON first
            arr = cJSON_Parse(value);
            if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                cJSON_AddItemToObject(resource, colname, arr);
            } else {
                // Check if it's a number
                char *endptr;
                long num = strtol(value, &endptr, 10);
                if (*endptr == '\0') {
                    if (strcmp(colname, "fcied") == 0)
                        cJSON_AddBoolToObject(resource, colname, (int)num);
                    else
                        cJSON_AddNumberToObject(resource, colname, num);
                } else {
                    cJSON_AddItemToObject(resource, colname, cJSON_CreateString(value));
                }
                cJSON_Delete(arr);
            }
        }
    }

    PQclear(res);

    // For FlexContainer/FlexContainerInstance, merge custom_attrs into the main resource object
    if (ty == RT_FCNT || ty == RT_FCIN || ty == RT_FCNTA) {
        cJSON *custom_attrs = cJSON_GetObjectItem(resource, "custom_attrs");
        if (custom_attrs && cJSON_IsObject(custom_attrs)) {
            // Merge each custom attribute into the main resource
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, custom_attrs) {
                if (item->string) {
                    // Duplicate the item and add it to the resource
                    cJSON_AddItemToObject(resource, item->string, cJSON_Duplicate(item, 1));
                }
            }
            // Remove the custom_attrs object as it's now merged
            cJSON_DeleteItemFromObject(resource, "custom_attrs");
        }
    }

    pg_unlock();
    return resource;
}

/**
 * @brief Get resource from db by resource ID
 * @param ri Resource ID
 * @param ty Resource type
 * @return cJSON* Resource object or NULL
 */
cJSON *db_get_resource(char *ri, ResourceType ty)
{
    char sql[1024];
    cJSON *resource = NULL;
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }

    char *table_name = get_table_name(ty);
    if (!table_name) {
        logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", ty);
        pg_unlock();
        return NULL;
    }

    sprintf(sql, "SELECT * FROM general, %s WHERE general.id=%s.id AND general.ri='%s';",
            table_name, table_name, ri);

    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Query failed: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    if (PQntuples(res) == 0) {
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    resource = cJSON_CreateObject();
    int cols = PQnfields(res);
    char *colname = NULL;
    cJSON *arr = NULL;

    for (int col = 0; col < cols; col++) {
        colname = PQfname(res, col);
        char *value = PQgetvalue(res, 0, col);

        if (strcmp(colname, "id") == 0)
            continue;

        if (value && strlen(value) > 0) {
            // Try to parse as JSON first
            arr = cJSON_Parse(value);
            if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                cJSON_AddItemToObject(resource, colname, arr);
            } else {
                // Check if it's a number
                char *endptr;
                long num = strtol(value, &endptr, 10);
                if (*endptr == '\0') {
                    if (strcmp(colname, "fcied") == 0)
                        cJSON_AddBoolToObject(resource, colname, (int)num);
                    else
                        cJSON_AddNumberToObject(resource, colname, num);
                } else {
                    cJSON_AddItemToObject(resource, colname, cJSON_CreateString(value));
                }
                cJSON_Delete(arr);
            }
        }
    }

    PQclear(res);

    // For FlexContainer/FlexContainerInstance, merge custom_attrs into the main resource object
    if (ty == RT_FCNT || ty == RT_FCIN || ty == RT_FCNTA) {
        cJSON *custom_attrs = cJSON_GetObjectItem(resource, "custom_attrs");
        if (custom_attrs && cJSON_IsObject(custom_attrs)) {
            // Merge each custom attribute into the main resource
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, custom_attrs) {
                if (item->string) {
                    // Duplicate the item and add it to the resource
                    cJSON_AddItemToObject(resource, item->string, cJSON_Duplicate(item, 1));
                }
            }
            // Remove the custom_attrs object as it's now merged
            cJSON_DeleteItemFromObject(resource, "custom_attrs");
        }
    }

    pg_unlock();
    return resource;
}

// PostgreSQL specific helper functions for parameter binding
static char *pg_escape_string_value(const char *value)
{
    if (!value) return NULL;
    
    PGconn *conn = get_pg_conn();
    if (!conn) return NULL;

    size_t len = strlen(value);
    char *escaped = malloc(len * 2 + 1);
    PQescapeStringConn(conn, escaped, value, len, NULL);
    return escaped;
}

static char *pg_format_json_value(cJSON *obj)
{
    char *json_str = cJSON_PrintUnformatted(obj);
    char *escaped = pg_escape_string_value(json_str);
    free(json_str);
    return escaped;
}

/**
 * @brief Store resource to db
 * @param obj Resource object
 * @param uri Resource URI
 * @return 0 if success, -1 if failed
 */
int db_store_resource(cJSON *obj, char *uri)
{
    logger("DB", LOG_LEVEL_DEBUG, "Call db_store_resource with URI: %s", uri ? uri : "NULL");
    
    // Debug: Print the entire resource object
    debug_print_cjson("Resource Object", obj);
    
    char *sql = NULL;
    cJSON *pjson = NULL;
    cJSON *GENERAL_ATTR = cJSON_GetObjectItem(ATTRIBUTES, "general");
    int general_cnt = cJSON_GetArraySize(GENERAL_ATTR);
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    int started_tx = 0;
    if (!conn) {
        pg_unlock();
        return -1;
    }

    if (!obj) {
        logger("DB", LOG_LEVEL_ERROR, "Resource object is NULL");
        pg_unlock();
        return -1;
    }

    cJSON *ty_obj = cJSON_GetObjectItem(obj, "ty");
    if (!ty_obj) {
        logger("DB", LOG_LEVEL_ERROR, "Missing 'ty' field in resource object");
        pg_unlock();
        return -1;
    }
    ResourceType ty = ty_obj->valueint;
    logger("DB", LOG_LEVEL_DEBUG, "Resource type: %d", ty);
    
    // Debug: Print key fields
    debug_print_cjson_type_and_value("ty field", ty_obj);
    debug_print_cjson_type_and_value("ri field", cJSON_GetObjectItem(obj, "ri"));
    debug_print_cjson_type_and_value("rn field", cJSON_GetObjectItem(obj, "rn"));
    debug_print_cjson_type_and_value("pi field", cJSON_GetObjectItem(obj, "pi"));

    // Build INSERT statement with CTE (single round-trip)
    cJSON *specific_attr = cJSON_GetObjectItem(ATTRIBUTES, get_resource_key(ty));
    if (!specific_attr) {
        logger("DB", LOG_LEVEL_ERROR, "No specific attributes found for resource type %d", ty);
        pg_unlock();
        return -1;
    }

    char *table_name = get_table_name(ty);
    if (!table_name) {
        logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", ty);
        pg_unlock();
        return -1;
    }

    if (pg_tx_depth == 0) {
        res = PQexec(conn, "BEGIN");
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to begin transaction: %s", PQerrorMessage(conn));
            PQclear(res);
            pg_unlock();
            return -1;
        }
        PQclear(res);
        started_tx = 1;
    }

    sql = malloc(4096);
    sql[0] = '\0';
    strcat(sql, "WITH ins AS (INSERT INTO general (");
    for (int i = 0; i < general_cnt; i++) {
        strcat(sql, cJSON_GetArrayItem(GENERAL_ATTR, i)->string);
        if (i < general_cnt - 1) strcat(sql, ",");
    }
    strcat(sql, ") VALUES (");

    for (int i = 0; i < general_cnt; i++) {
        char *attr = cJSON_GetArrayItem(GENERAL_ATTR, i)->string;
        if (strcmp(attr, "uri") == 0) {
            char *escaped_uri = pg_escape_string_value(uri);
            sprintf(sql + strlen(sql), "'%s'", escaped_uri);
            free(escaped_uri);
        } else {
            pjson = cJSON_GetObjectItem(obj, attr);
            if (pjson) {
                if (cJSON_IsString(pjson)) {
                    char *escaped = pg_escape_string_value(pjson->valuestring);
                    sprintf(sql + strlen(sql), "'%s'", escaped);
                    free(escaped);
                } else if (cJSON_IsNumber(pjson)) {
                    sprintf(sql + strlen(sql), "%d", pjson->valueint);
                } else if (cJSON_IsTrue(pjson)) {
                    strcat(sql, "1");
                } else if (cJSON_IsFalse(pjson)) {
                    strcat(sql, "0");
                } else if (cJSON_IsArray(pjson) || cJSON_IsObject(pjson)) {
                    char *escaped = pg_format_json_value(pjson);
                    sprintf(sql + strlen(sql), "'%s'", escaped);
                    free(escaped);
                } else {
                    strcat(sql, "NULL");
                }
            } else {
                strcat(sql, "NULL");
            }
        }
        if (i < general_cnt - 1) strcat(sql, ",");
    }
    strcat(sql, ") RETURNING id) INSERT INTO ");
    strcat(sql, table_name);
    strcat(sql, " (id, ");

    for (int i = 0; i < cJSON_GetArraySize(specific_attr); i++) {
        strcat(sql, cJSON_GetArrayItem(specific_attr, i)->string);
        if (i < cJSON_GetArraySize(specific_attr) - 1) strcat(sql, ",");
    }
    strcat(sql, ") SELECT id, ");

    for (int i = 0; i < cJSON_GetArraySize(specific_attr); i++) {
        pjson = cJSON_GetObjectItem(obj, cJSON_GetArrayItem(specific_attr, i)->string);
        if (pjson) {
            if (cJSON_IsString(pjson)) {
                char *escaped = pg_escape_string_value(pjson->valuestring);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else if (cJSON_IsNumber(pjson)) {
                sprintf(sql + strlen(sql), "%d", pjson->valueint);
            } else if (cJSON_IsTrue(pjson)) {
                strcat(sql, "1");
            } else if (cJSON_IsFalse(pjson)) {
                strcat(sql, "0");
            } else if (cJSON_IsArray(pjson) || cJSON_IsObject(pjson)) {
                char *escaped = pg_format_json_value(pjson);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else {
                strcat(sql, "NULL");
            }
        } else {
            strcat(sql, "NULL");
        }
        if (i < cJSON_GetArraySize(specific_attr) - 1) strcat(sql, ",");
    }
    strcat(sql, " FROM ins;");

    logger("DB", LOG_LEVEL_DEBUG, "Executing General+Specific INSERT: %s", sql);
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to insert resource: %s", PQerrorMessage(conn));
        logger("DB", LOG_LEVEL_ERROR, "Failed SQL was: %s", sql);
        PQclear(res);
        free(sql);
        if (started_tx)
            PQexec(conn, "ROLLBACK");
        pg_unlock();
        return -1;
    }
    PQclear(res);
    logger("DB", LOG_LEVEL_DEBUG, "General+Specific INSERT successful");

    if (started_tx) {
        res = PQexec(conn, "COMMIT");
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to commit transaction: %s", PQerrorMessage(conn));
            PQclear(res);
            free(sql);
            pg_unlock();
            return -1;
        }
        PQclear(res);
    }

    free(sql);
    logger("DB", LOG_LEVEL_DEBUG, "db_store_resource completed successfully");
    pg_unlock();
    return 1;
}

int db_update_resource(cJSON *obj, char *ri, ResourceType ty)
{
    logger("DB", LOG_LEVEL_DEBUG, "Call db_update_resource [RI]: %s", ri);
    char *sql = NULL;
    cJSON *pjson = NULL;
    cJSON *GENERAL_ATTR = cJSON_GetObjectItem(ATTRIBUTES, "general");
    int general_cnt = cJSON_GetArraySize(GENERAL_ATTR);
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    int started_tx = 0;
    if (!conn) {
        pg_unlock();
        return 0;
    }

    // Begin transaction
    if (pg_tx_depth == 0) {
        res = PQexec(conn, "BEGIN");
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to begin transaction: %s", PQerrorMessage(conn));
            PQclear(res);
            pg_unlock();
            return 0;
        }
        PQclear(res);
        started_tx = 1;
    }

    sql = malloc(2048);
    int has_general_updates = 0;
    
    // Build UPDATE statement for general table
    sprintf(sql, "UPDATE general SET ");
    for (int i = 0; i < general_cnt; i++) {
        char *attr = cJSON_GetArrayItem(GENERAL_ATTR, i)->string;
        if (cJSON_GetObjectItem(obj, attr)) {
            if (has_general_updates > 0) strcat(sql, ", ");
            strcat(sql, attr);
            strcat(sql, "=");
            
            pjson = cJSON_GetObjectItem(obj, attr);
            if (cJSON_IsString(pjson)) {
                char *escaped = pg_escape_string_value(pjson->valuestring);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else if (cJSON_IsNumber(pjson)) {
                sprintf(sql + strlen(sql), "%d", pjson->valueint);
            } else if (cJSON_IsTrue(pjson)) {
                strcat(sql, "1");
            } else if (cJSON_IsFalse(pjson)) {
                strcat(sql, "0");
            } else if (cJSON_IsArray(pjson) || cJSON_IsObject(pjson)) {
                char *escaped = pg_format_json_value(pjson);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else {
                strcat(sql, "NULL");
            }
            has_general_updates++;
        }
    }
    
    if (has_general_updates > 0) {
        char *escaped_ri = pg_escape_string_value(ri);
        sprintf(sql + strlen(sql), " WHERE ri='%s';", escaped_ri);
        free(escaped_ri);

        res = PQexec(conn, sql);
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to update general table: %s", PQerrorMessage(conn));
            PQclear(res);
            free(sql);
            if (started_tx)
                PQexec(conn, "ROLLBACK");
            pg_unlock();
            return 0;
        }
        PQclear(res);
    }

    // Update specific table
    cJSON *specific_attr = cJSON_GetObjectItem(ATTRIBUTES, get_resource_key(ty));
    int has_specific_updates = 0;

    char *table_name = get_table_name(ty);
    if (!table_name) {
        logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", ty);
        free(sql);
        if (started_tx)
            PQexec(conn, "ROLLBACK");
        pg_unlock();
        return 0;
    }

    sql[0] = '\0';
    sprintf(sql, "UPDATE %s SET ", table_name);
    for (int i = 0; i < cJSON_GetArraySize(specific_attr); i++) {
        char *attr = cJSON_GetArrayItem(specific_attr, i)->string;
        if (cJSON_GetObjectItem(obj, attr)) {
            if (has_specific_updates > 0) strcat(sql, ", ");
            strcat(sql, attr);
            strcat(sql, "=");
            
            pjson = cJSON_GetObjectItem(obj, attr);
            if (cJSON_IsString(pjson)) {
                char *escaped = pg_escape_string_value(pjson->valuestring);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else if (cJSON_IsNumber(pjson)) {
                sprintf(sql + strlen(sql), "%d", pjson->valueint);
            } else if (cJSON_IsTrue(pjson)) {
                strcat(sql, "1");
            } else if (cJSON_IsFalse(pjson)) {
                strcat(sql, "0");
            } else if (cJSON_IsArray(pjson) || cJSON_IsObject(pjson)) {
                char *escaped = pg_format_json_value(pjson);
                sprintf(sql + strlen(sql), "'%s'", escaped);
                free(escaped);
            } else {
                strcat(sql, "NULL");
            }
            has_specific_updates++;
        }
    }
    
    if (has_specific_updates > 0) {
        char *escaped_ri = pg_escape_string_value(ri);
        sprintf(sql + strlen(sql), " WHERE id=(SELECT id FROM general WHERE ri='%s');", escaped_ri);
        free(escaped_ri);

        res = PQexec(conn, sql);
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to update %s table: %s", table_name, PQerrorMessage(conn));
            PQclear(res);
            free(sql);
            if (started_tx)
                PQexec(conn, "ROLLBACK");
            pg_unlock();
            return 0;
        }
        PQclear(res);
    }

    // Commit transaction
    if (started_tx) {
        res = PQexec(conn, "COMMIT");
        if (PQresultStatus(res) != PGRES_COMMAND_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed to commit transaction: %s", PQerrorMessage(conn));
            PQclear(res);
            free(sql);
            pg_unlock();
            return 0;
        }
        PQclear(res);
    }

    free(sql);
    pg_unlock();
    return 1;
}

int db_delete_onem2m_resource(RTNode *rtnode)
{
    char *ri = get_ri_rtnode(rtnode);
    logger("DB", LOG_LEVEL_DEBUG, "Delete [RI] %s", ri);
    char sql[1024] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }
    
    if (!ri) {
        pg_unlock();
        return 0;
    }

    char *escaped_uri = pg_escape_string_value(get_uri_rtnode(rtnode));
    char *escaped_ri = pg_escape_string_value(ri);
    
    sprintf(sql, "DELETE FROM general WHERE uri LIKE '%s/%%' OR ri='%s';", escaped_uri, escaped_ri);
    logger("DB", LOG_LEVEL_DEBUG, "SQL : %s", sql);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot delete resource: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_uri);
        free(escaped_ri);
        pg_unlock();
        return 0;
    }
    PQclear(res);
    
    free(escaped_uri);
    free(escaped_ri);
    pg_unlock();
    return 1;
}

int db_delete_one_cin_mni(RTNode *cnt)
{
    char sql[1024] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return -1;
    }
    char *latest_ri = NULL;
    int latest_cs = 0;

    if (!cnt) {
        logger("DB", LOG_LEVEL_ERROR, "CNT node is NULL");
        pg_unlock();
        return -1;
    }

    char *cnt_ri = get_ri_rtnode(cnt);
    if (!cnt_ri) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from CNT node");
        pg_unlock();
        return -1;
    }

    char *escaped_cnt_ri = pg_escape_string_value(cnt_ri);
    
    // Find the oldest CIN (lowest lt value) under this CNT
    sprintf(sql, "SELECT general.ri, cin.cs FROM general, cin WHERE general.pi='%s' AND general.id = cin.id ORDER BY general.lt ASC LIMIT 1;", escaped_cnt_ri);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to select oldest CIN: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_cnt_ri);
        pg_unlock();
        return -1;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_DEBUG, "No CIN found to delete under CNT: %s", cnt_ri);
        PQclear(res);
        free(escaped_cnt_ri);
        pg_unlock();
        return 0;
    }

    // Get the RI and CS of the oldest CIN
    latest_ri = PQgetvalue(res, 0, 0);
    latest_cs = atoi(PQgetvalue(res, 0, 1));

    logger("DB", LOG_LEVEL_DEBUG, "latest_ri: %s, latest_cs: %d", latest_ri, latest_cs);

    // Create a copy of latest_ri since PQclear will free the result
    char *ri_copy = strdup(latest_ri);
    PQclear(res);

    // Delete the oldest CIN resource from general table (cascade will handle cin table)
    char *escaped_ri = pg_escape_string_value(ri_copy);
    sprintf(sql, "DELETE FROM general WHERE ri='%s';", escaped_ri);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot delete resource from general: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_cnt_ri);
        free(escaped_ri);
        free(ri_copy);
        pg_unlock();
        return -1;
    }
    PQclear(res);

    free(escaped_cnt_ri);
    free(escaped_ri);
    free(ri_copy);
    pg_unlock();
    return latest_cs;
}

RTNode *db_get_all_resource_as_rtnode()
{
    logger("DB", LOG_LEVEL_DEBUG, "Call db_get_all_resource_as_rtnode");

    char sql[1024] = {0};
    PGresult *res, *res2;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }
    RTNode *head = NULL, *rtnode = NULL;
    cJSON *json, *arr;

    // Select all resources except CIN (ty=4), Sub (ty=23) and FCIN (ty=58)
    sprintf(sql, "SELECT * FROM general WHERE ty != 4 AND ty != 23 AND ty != 58;");
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select from general: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    int rows = PQntuples(res);
    int cols = PQnfields(res);

    for (int row = 0; row < rows; row++) {
        json = cJSON_CreateObject();
        
        // Process general table columns
        for (int col = 0; col < cols; col++) {
            char *colname = PQfname(res, col);
            char *value = PQgetvalue(res, row, col);

            if (value && strlen(value) > 0) {
                // Try to parse as JSON first
                arr = cJSON_Parse(value);
                if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                    cJSON_AddItemToObject(json, colname, arr);
                } else {
                    // Check if it's a number
                    char *endptr;
                    long num = strtol(value, &endptr, 10);
                    if (*endptr == '\0') {
                        cJSON_AddNumberToObject(json, colname, num);
                    } else {
                        cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                    }
                    cJSON_Delete(arr);
                }
            }
        }

        // Get resource type and fetch specific table data
        int ty = cJSON_GetObjectItem(json, "ty")->valueint;
        int id = cJSON_GetObjectItem(json, "id")->valueint;

        char *table_name = get_table_name(ty);
        if (!table_name) {
            logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", ty);
            cJSON_Delete(json);
            continue;
        }

        char sql2[1024] = {0};
        sprintf(sql2, "SELECT * FROM %s WHERE id=%d;", table_name, id);

        res2 = PQexec(conn, sql2);
        if (PQresultStatus(res2) != PGRES_TUPLES_OK) {
            logger("DB", LOG_LEVEL_ERROR, "Failed select from %s: %s", table_name, PQerrorMessage(conn));
            PQclear(res2);
            cJSON_Delete(json);
            continue;
        }

        if (PQntuples(res2) > 0) {
            int cols2 = PQnfields(res2);
            for (int col = 0; col < cols2; col++) {
                char *colname = PQfname(res2, col);
                char *value = PQgetvalue(res2, 0, col);

                if (strcmp(colname, "id") == 0) continue;

                if (value && strlen(value) > 0) {
                    // Try to parse as JSON first
                    arr = cJSON_Parse(value);
                    if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                        cJSON_AddItemToObject(json, colname, arr);
                    } else {
                        // Check if it's a number
                        char *endptr;
                        long num = strtol(value, &endptr, 10);
                        if (*endptr == '\0') {
                            if (strcmp(colname, "fcied") == 0)
                                cJSON_AddBoolToObject(json, colname, (int)num);
                            else
                                cJSON_AddNumberToObject(json, colname, num);
                        } else {
                            cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                        }
                        cJSON_Delete(arr);
                    }
                }
            }
        }
        PQclear(res2);

        // Remove id from JSON object
        cJSON_DeleteItemFromObject(json, "id");

        // FCNT: custom_attrs를 top-level로 병합 후 제거 (db_get_resource와 동일)
        if (ty == RT_FCNT || ty == RT_FCNTA) {
            cJSON *custom_attrs = cJSON_GetObjectItem(json, "custom_attrs");
            if (custom_attrs && cJSON_IsObject(custom_attrs)) {
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, custom_attrs) {
                    if (item->string) {
                        cJSON_AddItemToObject(json, item->string, cJSON_Duplicate(item, 1));
                    }
                }
                cJSON_DeleteItemFromObject(json, "custom_attrs");
            }
        }

        // Create RTNode and add to list
        if (!head) {
            head = create_rtnode(json, ty);
            rtnode = head;
        } else {
            rtnode->sibling_right = create_rtnode(json, ty);
            rtnode->sibling_right->sibling_left = rtnode;
            rtnode = rtnode->sibling_right;
        }
    }

    PQclear(res);
    pg_unlock();
    return head;
}

RTNode *db_get_cin_rtnode_list(RTNode *parent_rtnode)
{
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_cin_rtnode_list");

    if (!parent_rtnode) {
        logger("DB", LOG_LEVEL_ERROR, "Parent rtnode is NULL");
        return NULL;
    }

    char *pi = get_ri_rtnode(parent_rtnode);
    if (!pi) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from parent rtnode");
        return NULL;
    }

    char sql[1024] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }
    RTNode *head = NULL, *rtnode = NULL;
    cJSON *json, *arr;

    char *escaped_pi = pg_escape_string_value(pi);
    sprintf(sql, "SELECT * FROM general, cin WHERE general.pi='%s' AND general.id=cin.id ORDER BY general.id ASC;", escaped_pi);

    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_pi);
        pg_unlock();
        return NULL;
    }

    int rows = PQntuples(res);
    int cols = PQnfields(res);

    for (int row = 0; row < rows; row++) {
        json = cJSON_CreateObject();
        
        for (int col = 0; col < cols; col++) {
            char *colname = PQfname(res, col);
            char *value = PQgetvalue(res, row, col);

            if (strcmp(colname, "id") == 0) continue;
            
            if (value && strlen(value) > 0) {
                // Try to parse as JSON first
                arr = cJSON_Parse(value);
                if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                    cJSON_AddItemToObject(json, colname, arr);
                } else {
                    // Check if it's a number
                    char *endptr;
                    long num = strtol(value, &endptr, 10);
                    if (*endptr == '\0') {
                        cJSON_AddNumberToObject(json, colname, num);
                    } else {
                        cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                    }
                    cJSON_Delete(arr);
                }
            }
        }

        // Create RTNode and add to list
        if (!head) {
            head = create_rtnode(json, RT_CIN);
            rtnode = head;
        } else {
            rtnode->sibling_right = create_rtnode(json, RT_CIN);
            rtnode->sibling_right->sibling_left = rtnode;
            rtnode = rtnode->sibling_right;
        }
    }

    PQclear(res);
    free(escaped_pi);
    pg_unlock();
    return head;
}

RTNode *db_get_latest_cins()
{
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_latest_cins");

    char sql[1024] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }
    RTNode *head = NULL, *rtnode = NULL;
    cJSON *json, *arr;

    // Get the latest CIN (highest id) for each CNT (grouped by pi)
    sprintf(sql, "SELECT * FROM general, cin WHERE general.id IN (SELECT max(id) FROM general WHERE ty=4 GROUP BY pi) AND general.id=cin.id;");
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    int rows = PQntuples(res);
    int cols = PQnfields(res);

    for (int row = 0; row < rows; row++) {
        json = cJSON_CreateObject();
        
        for (int col = 0; col < cols; col++) {
            char *colname = PQfname(res, col);
            char *value = PQgetvalue(res, row, col);

            if (strcmp(colname, "id") == 0) continue;
            
            if (value && strlen(value) > 0) {
                // Try to parse as JSON first
                arr = cJSON_Parse(value);
                if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                    cJSON_AddItemToObject(json, colname, arr);
                } else {
                    // Check if it's a number
                    char *endptr;
                    long num = strtol(value, &endptr, 10);
                    if (*endptr == '\0') {
                        cJSON_AddNumberToObject(json, colname, num);
                    } else {
                        cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                    }
                    cJSON_Delete(arr);
                }
            }
        }

        // Create RTNode and add to list
        if (!head) {
            head = create_rtnode(json, RT_CIN);
            rtnode = head;
        } else {
            rtnode->sibling_right = create_rtnode(json, RT_CIN);
            rtnode->sibling_right->sibling_left = rtnode;
            rtnode = rtnode->sibling_right;
        }
    }

    PQclear(res);
    pg_unlock();
    return head;
}

cJSON *db_get_cin_laol(RTNode *parent_rtnode, int laol)
{
    if (!parent_rtnode) {
        logger("DB", LOG_LEVEL_ERROR, "Parent rtnode is NULL");
        return NULL;
    }

    char sql[1024] = {0};
    char *ord = NULL;
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }
    cJSON *json, *arr;

    // Determine order (Latest: DESC, Oldest: ASC)
    switch (laol) {
    case 0:
        ord = "DESC";
        break;
    case 1:
        ord = "ASC";
        break;
    default:
        logger("DB", LOG_LEVEL_DEBUG, "Invalid la ol flag");
        pg_unlock();
        return NULL;
    }

    char *parent_ri = get_ri_rtnode(parent_rtnode);
    if (!parent_ri) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from parent rtnode");
        pg_unlock();
        return NULL;
    }

    char *escaped_pi = pg_escape_string_value(parent_ri);
    sprintf(sql, "SELECT * FROM general, cin WHERE general.pi='%s' AND general.id = cin.id ORDER BY general.lt %s, general.id %s LIMIT 1;", escaped_pi, ord, ord);
    
    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_pi);
        pg_unlock();
        return NULL;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_DEBUG, "No CIN found for parent: %s", parent_ri);
        PQclear(res);
        free(escaped_pi);
        pg_unlock();
        return NULL;
    }

    json = cJSON_CreateObject();
    int cols = PQnfields(res);
    
    for (int col = 0; col < cols; col++) {
        char *colname = PQfname(res, col);
        char *value = PQgetvalue(res, 0, col);

        if (strcmp(colname, "id") == 0) continue;
        
        if (value && strlen(value) > 0) {
            // Try to parse as JSON first
            arr = cJSON_Parse(value);
            if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                cJSON_AddItemToObject(json, colname, arr);
            } else {
                // Check if it's a number
                char *endptr;
                long num = strtol(value, &endptr, 10);
                if (*endptr == '\0') {
                    cJSON_AddNumberToObject(json, colname, num);
                } else {
                    cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                }
                cJSON_Delete(arr);
            }
        }
    }

    PQclear(res);
    free(escaped_pi);
    pg_unlock();
    return json;
}

/* ===========================================================================
 * db_get_descendants – static metadata and helper functions
 * 함수는 원형만 선언, 실제 구현은 파일 최하단에.
 * ===========================================================================*/

// Resource-type → 비교 연산자 및 컬럼 매핑을 위한 구조체와 상수 정의
typedef enum {
    FC_OP_EQ,             // = (Exact Match)
    FC_OP_LT,             // <
    FC_OP_GT,             // >
    FC_OP_LE,             // <=
    FC_OP_GE,             // >=
    FC_OP_CONTAINS,       // LIKE '%val%' (부분 일치 - cr, gn 등)
    FC_OP_STARTS_WITH,    // LIKE 'val%'  (전방 일치)
    FC_OP_ENDS_WITH,      // LIKE '%val'  (후방 일치)
    FC_OP_IN_ARRAY,   // LIKE '%"val"%' (JSON 배열 형태의 텍스트 검색 - lbl 전용)
    FC_OP_EXISTS          // IS NOT NULL (존재 여부 - pv, pvs)
} FcOp;
typedef struct {
    const char *short_name;
    int ty;
    const char *col;
    FcOp fcop;
} ResFcMap;
typedef struct {
    int ty;
    const char *cols;
} ResDetailCols;

/* Helper function prototypes */
static void fc_to_query(char *buf, int buf_size, const char* col, FcOp op, cJSON* val);
static const char *get_detail_cols(int ty);
static bool has_res_specific_fc(cJSON *fc);
static bool fc_needs_ty(int ty, int res_attrs[], int res_attrs_len);
static int append_general_fc(oneM2MPrimitive *o2pt, char *sql, cJSON *fc, const char *esc_uri, bool is_discover);
static void append_forbidden(oneM2MPrimitive *o2pt, char *sql, cJSON *fc);
static void append_res_fc(char *sql, cJSON *fc, int *res_attrs, int res_attrs_cnt, int and_flag);
static cJSON *row_to_cjson_object(PGresult *res, int row);
static int get_res_specific_fc_attrs(cJSON *fc, int *out_attrs);

/* Resource-type → comparison operators and column mappings */
static const ResFcMap RES_FC_MAP[] = {
    /* cin */
    {"cty",  RT_CIN,  "cnf",  FC_OP_EQ},
    {"sza",  RT_CIN,  "cs",   FC_OP_GE},
    {"szb",  RT_CIN,  "cs",   FC_OP_LT},
    {"con",  RT_CIN,  "con",  FC_OP_EQ},
    {"cnf",  RT_CIN,  "cnf",  FC_OP_EQ},
    {"cs",   RT_CIN,  "cs",   FC_OP_EQ},
    {"cr",   RT_CIN,  "cr",   FC_OP_CONTAINS}, // cr은 보통 부분일치 검색
    {"sts",  RT_CIN,  "st",   FC_OP_LT},
    {"stb",  RT_CIN,  "st",   FC_OP_GE},
    {"st",   RT_CIN,  "st",   FC_OP_EQ},
    
    /* cnt / fcnt */
    {"sts",  RT_CNT,  "st",   FC_OP_LT},
    {"stb",  RT_CNT,  "st",   FC_OP_GE},
    {"st",   RT_CNT,  "st",   FC_OP_EQ},
    {"mni",  RT_CNT,  "mni",  FC_OP_EQ},
    {"cni", RT_CNT, "cni", FC_OP_EQ},
    {"cr",   RT_CNT,  "cr",   FC_OP_CONTAINS},
    
    /* ae */
    {"api",  RT_AE,   "api",  FC_OP_EQ},
    {"aei",  RT_AE,   "aei",  FC_OP_EQ},
    {"apn",  RT_AE,   "apn",  FC_OP_CONTAINS},
    {"poa",  RT_AE,   "poa",  FC_OP_IN_ARRAY}, // poa는 단일 값이 배열에 있는지 체크
    
    /* grp */
    {"mid",  RT_GRP,  "mid",  FC_OP_IN_ARRAY},
    {"macp", RT_GRP,  "macp", FC_OP_IN_ARRAY},
    {"gn",   RT_GRP,  "gn",   FC_OP_CONTAINS},
    
    /* sub */
    {"nu",   RT_SUB,  "nu",   FC_OP_IN_ARRAY},
    
    /* acp */
    {"pv",   RT_ACP,  "pv",   FC_OP_EXISTS},
    {"pvs",  RT_ACP,  "pvs",  FC_OP_EXISTS},

    /* annc */
    {"lnk", RT_ACPA, "lnk", FC_OP_EQ},
    {"lnk", RT_AEA, "lnk", FC_OP_EQ},
    {"lnk", RT_CNTA, "lnk", FC_OP_EQ},
    {"lnk", RT_CINA, "lnk", FC_OP_EQ},
    {"lnk", RT_CBA, "lnk", FC_OP_EQ},
    {"lnk", RT_CSRA, "lnk", FC_OP_EQ},
    {"lnk", RT_GRPA, "lnk", FC_OP_EQ},
    {"lnk", RT_FCNTA, "lnk", FC_OP_EQ},
    {"lnk", RT_TSA, "lnk", FC_OP_EQ},
};
#define RES_FC_MAP_LEN (int)(sizeof(RES_FC_MAP) / sizeof(ResFcMap))
#define RES_DETAIL_COLS_LEN (int)(sizeof(RES_DETAIL_COLS) / sizeof(ResDetailCols))

cJSON *db_get_descendants(oneM2MPrimitive *o2pt, RTNode *target_node, bool is_discover) {
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_descendants");
    if (!o2pt) return NULL;
    
    cJSON *fc  = o2pt->fc;
    int rcn = o2pt->rcn;
    int needed_res_attrs[RES_FC_MAP_LEN], needed_res_attrs_cnt = 0;
    char sql[12288];
    char first_query_buf[12288];
    char general_where_buf[3000] = "";
    char res_where_buf[3000] = ""; 
    char ref_cols[32];

    bool need_details = (rcn == RCN_ATTRIBUTES_AND_CHILD_RESOURCES ||
                         rcn == RCN_CHILD_RESOURCES);
    needed_res_attrs_cnt = get_res_specific_fc_attrs(fc, needed_res_attrs);
    bool has_res_fc = fc && needed_res_attrs_cnt > 0;
    bool need_join = need_details || has_res_fc;
    
    // 참조 반환만 필요한 경우에 컬럼 설정.
    if (!need_details) {
       if (rcn == RCN_DISCOVERY_RESULT_REFERENCES) {
            snprintf(ref_cols, sizeof(ref_cols), "%s", o2pt->drt == DRT_STRUCTURED ? "uri" : "ri");
        } else {
            snprintf(ref_cols, sizeof(ref_cols), "rn as nm, ty as typ, %s as val", o2pt->drt == DRT_STRUCTURED ? "uri" : "ri");
        }
    } 

    /* Initialise result containers */
    cJSON *result = cJSON_CreateArray();

    // 여기 fc 없는지 제대로 체크(없다의 기준이 fu 같은 값은 없는거랑 마찬가지임)
    if (!fc) return result;

    char *uri = target_node->uri;

    /* Acquire pg_lock for the main queries */
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return result;
    }

    char *esc_uri = pg_escape_string_value(uri);
    if (!esc_uri) {
        pg_unlock();
        return result;
    }
    
    // LIMIT / OFFSET / sort direction 설정
    int lim = DEFAULT_DISCOVERY_LIMIT + 1; // 결과가 더 존재하는지 확인하기 위해 +1
    int ofst = 0;
    cJSON *lo, *oo;
    if (lo = cJSON_GetObjectItem(fc, "lim")) {
        if (lo && cJSON_IsNumber(lo)) {
            int req_lim = (int)lo->valuedouble;
            // 나중에 lim이 DEFAULT_DISCOVERY_LIMIT + 1인 경우 확인해서 응답에 더 존재하는지 여부 추가해줘야 함. 
            lim = (req_lim > DEFAULT_DISCOVERY_LIMIT) ? req_lim : DEFAULT_DISCOVERY_LIMIT + 1;
        }
    }
    if (oo = cJSON_GetObjectItem(fc, "ofst")) {
        if (oo && cJSON_IsNumber(oo)) ofst = (int)oo->valuedouble;
    }
    const char *sort_dir = (DEFAULT_DISCOVERY_SORT == SORT_DESC) ? "DESC" : "ASC";
    
    int and_flag = append_general_fc(o2pt, general_where_buf, fc, esc_uri, is_discover); // general fc 추가.

    PGresult *res;
    // join X 참조 반환
    if (!need_join) {
        snprintf(sql, sizeof(sql),
            "SELECT %s "
            "FROM general %s%s "
            "ORDER BY id %s LIMIT %d OFFSET %d;",
            ref_cols, general_where_buf, and_flag ? "": ")", sort_dir, lim, ofst);

        logger("DB", LOG_LEVEL_DEBUG, "desc SQL (no-join): %s", sql);
        res = PQexec(conn, sql);
        if (PQresultStatus(res) != PGRES_TUPLES_OK) {
            logger("DB", LOG_LEVEL_ERROR, "desc no-join failed: %s",
                   PQerrorMessage(conn));
        } else {
            int nrows = PQntuples(res);
            if (rcn == RCN_DISCOVERY_RESULT_REFERENCES) {
                for (int row = 0; row < nrows; row++) {
                    // uri 또는 ri 컬럼
                    char *val = PQgetvalue(res, row, 0);
                    cJSON *item = cJSON_CreateString(val);
                    cJSON_AddItemToArray(result, item);
                }
            } else {
                for (int row = 0; row < nrows; row++) {
                    cJSON *item = row_to_cjson_object(res, row);
                    cJSON_AddItemToArray(result, item);
                }
            }
        }
        PQclear(res);
        goto cleanup;
    }
    else {
        // 1차 query
        if (has_res_fc) {
            snprintf(first_query_buf, sizeof(first_query_buf),
                "SELECT DISTINCT ty FROM general %s%s;", general_where_buf, and_flag ? "" : ")");
        } else {
            snprintf(first_query_buf, sizeof(first_query_buf),
                "SELECT DISTINCT ty FROM "
                "(SELECT ty FROM general %s%s ORDER BY id %s LIMIT %d OFFSET %d) sub;"
                , general_where_buf, and_flag ? "" : ")", sort_dir, lim, ofst);
        }
        logger("DB", LOG_LEVEL_DEBUG, "desc 1차 SQL: %s", first_query_buf);

        res = PQexec(conn, first_query_buf);
        if (PQresultStatus(res) != PGRES_TUPLES_OK) {
            logger("DB", LOG_LEVEL_ERROR, "desc 1차 failed: %s",
                   PQerrorMessage(conn));
            PQclear(res);
            goto cleanup;
        }

        int ty_vals[64]; int ty_cnt = 0;
        for (int i = 0; i < PQntuples(res) && ty_cnt < 64; i++) {
            char *tv = PQgetvalue(res, i, 0);
            if (tv && strlen(tv) > 0) ty_vals[ty_cnt++] = atoi(tv);
        }
        PQclear(res);
        if (ty_cnt == 0) goto cleanup;

        int join_tys[64]; int join_cnt = 0;
        if (has_res_fc) {
            for (int i = 0; i < ty_cnt; i++) {
                int tv = ty_vals[i];
                // resource-specific FC가 존재하는 경우에 해당 ty가 FC에서 요구되는지 체크.
                // ex) cnt 타입이 조회되었지만 FC에 cin의 con 조건을 요구할 경우 cnt는 FC에서 요구되지 않으므로 join_tys에 포함되지 않음.
                if (!fc_needs_ty(tv, needed_res_attrs, needed_res_attrs_cnt)) continue;
                join_tys[join_cnt++] = tv;
            }
            append_res_fc(res_where_buf, fc, needed_res_attrs, needed_res_attrs_cnt, and_flag);
            
        } else {
            for (int i = 0; i < ty_cnt; i++) {
                join_tys[join_cnt++] = ty_vals[i];
            }
            if (!and_flag) {
                strcat(general_where_buf, ")");
            }
        }
        
        if (join_cnt == 0) goto cleanup;
        
        // 참조 반환 only
        if (!need_details) {
            snprintf(sql, sizeof(sql),
            "WITH combined AS (");

            int joined_cnt = 0;
            for (int i = 0; i < join_cnt; i++) {
                int tv = join_tys[i];
                const char *tbl = get_table_name(tv);
                if (!tbl) {
                    logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", tv);
                    continue;
                }

                char join_query[8000];
                snprintf(join_query, sizeof(join_query),
                    "%sSELECT id, ty, rn, uri, ri "
                    "FROM general JOIN %s USING(id) %s %s ORDER BY id %s LIMIT %d)",
                    (joined_cnt > 0) ? " UNION ALL (" : "(",
                    tbl,
                    general_where_buf,
                    needed_res_attrs_cnt ? res_where_buf : "",
                    sort_dir,
                    lim+ofst);
                strcat(sql, join_query);
                joined_cnt++;
            }

            char tail[128];
            snprintf(tail, sizeof(tail),
                ") SELECT %s FROM combined ORDER BY id %s LIMIT %d OFFSET %d;",ref_cols, sort_dir, lim, ofst);
            strcat(sql, tail);

            logger("DB", LOG_LEVEL_DEBUG, "desc 2차 ref UNION SQL: %s", sql);
            res = PQexec(conn, sql);

            if (PQresultStatus(res) != PGRES_TUPLES_OK) {
                logger("DB", LOG_LEVEL_ERROR, "desc ref UNION failed: %s",
                       PQerrorMessage(conn));
            } else {
                int nrows = PQntuples(res);
                if (rcn == RCN_DISCOVERY_RESULT_REFERENCES) {
                    for (int row = 0; row < nrows; row++) {
                        // uri 또는 ri 컬럼
                        char *val = PQgetvalue(res, row, 0);
                        cJSON *item = cJSON_CreateString(val);
                        cJSON_AddItemToArray(result, item);
                    }
                } else {
                    for (int row = 0; row < nrows; row++) {
                        cJSON *item = row_to_cjson_object(res, row);
                        cJSON_AddItemToArray(result, item);
                    }
                }
            }
            PQclear(res);

        // 상세 반환
        } else {
            snprintf(sql, sizeof(sql),
                "WITH combined AS (");
            int joined_cnt = 0;
            for (int i = 0; i < join_cnt; i++) {
                int tv = join_tys[i];
                const char *tbl = get_table_name(tv);
                if (!tbl) {
                    logger("DB", LOG_LEVEL_ERROR, "No table name mapped for resource type %d", tv);
                    continue;
                }
                // const char *detail_cols = get_detail_cols(tv);
                char join_query[8000];


                snprintf(join_query, sizeof(join_query),
                    "%sSELECT id, ri, pi, ty, jsonb_strip_nulls(to_jsonb(x) - 'id') as obj "
                    "FROM (SELECT *"
                    "FROM general "
                    "JOIN %s USING(id) %s %s ORDER BY id %s LIMIT %d) as x",
                    (joined_cnt > 0) ? " UNION ALL " : " ",
                    tbl, general_where_buf, res_where_buf, sort_dir, lim+ofst);

                strcat(sql, join_query);
                joined_cnt++;
            }
            char tail[128];
            snprintf(tail, sizeof(tail),
                ") SELECT ri, pi, ty, obj FROM combined ORDER BY id %s LIMIT %d OFFSET %d;", sort_dir, lim, ofst);
            strcat(sql, tail);
            logger("DB", LOG_LEVEL_DEBUG, "desc 2차 detail JOIN SQL: %s", sql);

            res = PQexec(conn, sql);

            if (PQresultStatus(res) != PGRES_TUPLES_OK) {
                logger("DB", LOG_LEVEL_ERROR, "desc detail JOIN failed: %s",
                       PQerrorMessage(conn));
                PQclear(res);
            }

            // 결과를 일단 바로 배열로 넣어주고 계층화는 make_response_body 에서 처리.
            int nrows = PQntuples(res);
            for (int row = 0; row < nrows; row++) {
                cJSON *obj = row_to_cjson_object(res, row);
                cJSON_AddItemToArray(result, obj);
            }
            PQclear(res);
        }
    }

cleanup:
    free(esc_uri);
    pg_unlock();
    return result;
}

cJSON *db_get_filter_criteria(oneM2MPrimitive *o2pt)
{
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_filter_criteria");
    
    if (!o2pt || !o2pt->fc) {
        logger("DB", LOG_LEVEL_ERROR, "Invalid parameters for filter criteria");
        return cJSON_CreateArray();
    }

    char sql[8192] = {0};
    char buf[256] = {0};
    PGresult *res;
    cJSON *fc = o2pt->fc;
    cJSON *pjson = NULL, *ptr = NULL;
    cJSON *json = cJSON_CreateArray();
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return json;
    }
    int fo = cJSON_GetNumberValue(cJSON_GetObjectItem(fc, "fo"));

    char *uri = o2pt->to;
    if (strncmp(o2pt->to, CSE_BASE_NAME, strlen(CSE_BASE_NAME)) != 0) {
        uri = ri_to_uri(o2pt->to);
    }

    char *escaped_uri = pg_escape_string_value(uri);
    
    // Build base query
    if (o2pt->drt == DRT_STRUCTURED) {
        sprintf(sql, "SELECT rn, ty, uri FROM general WHERE uri LIKE '%s/%%'", escaped_uri);
    } else {
        sprintf(sql, "SELECT rn, ty, ri FROM general WHERE uri LIKE '%s/%%'", escaped_uri);
    }

    // Add level filter
    if ((pjson = cJSON_GetObjectItem(fc, "lvl"))) {
        sprintf(buf, " AND uri NOT LIKE '%s/%%", escaped_uri);
        strcat(sql, buf);
        for (int i = 0; i < pjson->valueint; i++) {
            strcat(sql, "/%%");
        }
        strcat(sql, "'");
    }

    // Add creation time filters
    if ((pjson = cJSON_GetObjectItem(fc, "cra"))) {
        char *escaped_cra = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND ct > '%s'", escaped_cra);
        strcat(sql, buf);
        free(escaped_cra);
    }
    if ((pjson = cJSON_GetObjectItem(fc, "crb"))) {
        char *escaped_crb = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND ct <= '%s'", escaped_crb);
        strcat(sql, buf);
        free(escaped_crb);
    }

    // Add expiration time filters
    if ((pjson = cJSON_GetObjectItem(fc, "exa"))) {
        char *escaped_exa = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND et > '%s'", escaped_exa);
        strcat(sql, buf);
        free(escaped_exa);
    }
    if ((pjson = cJSON_GetObjectItem(fc, "exb"))) {
        char *escaped_exb = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND et <= '%s'", escaped_exb);
        strcat(sql, buf);
        free(escaped_exb);
    }

    // Add modification time filters
    if ((pjson = cJSON_GetObjectItem(fc, "ms"))) {
        char *escaped_ms = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND lt > '%s'", escaped_ms);
        strcat(sql, buf);
        free(escaped_ms);
    }
    if ((pjson = cJSON_GetObjectItem(fc, "us"))) {
        char *escaped_us = pg_escape_string_value(pjson->valuestring);
        sprintf(buf, " AND lt <= '%s'", escaped_us);
        strcat(sql, buf);
        free(escaped_us);
    }

    // Add type filter
    if ((pjson = cJSON_GetObjectItem(fc, "ty"))) {
        strcat(sql, " AND (");
        if (cJSON_IsArray(pjson)) {
            int first = 1;
            cJSON_ArrayForEach(ptr, pjson) {
                if (!first) strcat(sql, " OR ");
                sprintf(buf, "ty = %d", ptr->valueint);
                strcat(sql, buf);
                first = 0;
            }
        } else if (cJSON_IsNumber(pjson)) {
            sprintf(buf, "ty = %d", pjson->valueint);
            strcat(sql, buf);
        }
        strcat(sql, ")");
    }

    // Add label filter
    if ((pjson = cJSON_GetObjectItem(fc, "lbl"))) {
        strcat(sql, " AND (");
        if (cJSON_IsArray(pjson)) {
            int first = 1;
            cJSON_ArrayForEach(ptr, pjson) {
                if (!first) strcat(sql, " OR ");
                char *escaped_lbl = pg_escape_string_value(cJSON_GetStringValue(ptr));
                sprintf(buf, "lbl LIKE '%%\"%s\"%%'", escaped_lbl);
                strcat(sql, buf);
                free(escaped_lbl);
                first = 0;
            }
        } else if (cJSON_IsString(pjson)) {
            char *escaped_lbl = pg_escape_string_value(cJSON_GetStringValue(pjson));
            sprintf(buf, "lbl LIKE '%%\"%s\"%%'", escaped_lbl);
            strcat(sql, buf);
            free(escaped_lbl);
        }
        strcat(sql, ")");
    }

    // Add stateTag filters
    if ((pjson = cJSON_GetObjectItem(fc, "sts"))) {
        sprintf(buf, " AND id IN (SELECT id FROM cnt WHERE st < %d UNION SELECT id FROM fcnt WHERE st < %d)", pjson->valueint, pjson->valueint);
        strcat(sql, buf);
    }
    if ((pjson = cJSON_GetObjectItem(fc, "stb"))) {
        sprintf(buf, " AND id IN (SELECT id FROM cnt WHERE st >= %d UNION SELECT id FROM fcnt WHERE st >= %d)", pjson->valueint, pjson->valueint);
        strcat(sql, buf);
    }

    // Keep PostgreSQL discovery filtering aligned with the SQLite backend:
    // exclude subtrees whose ACPs do not grant discovery privileges.
    cJSON *acpiList = getNonDiscoverableAcp(o2pt, rt->cb);
    cJSON *forbiddenURI = getForbiddenUri(acpiList);
    if (forbiddenURI && cJSON_GetArraySize(forbiddenURI) > 0) {
        int first_forbidden = 1;
        cJSON_ArrayForEach(ptr, forbiddenURI) {
            if (cJSON_IsString(ptr)) {
                char *escaped_forbidden = pg_escape_string_value(cJSON_GetStringValue(ptr));
                if (first_forbidden) {
                    strcat(sql, " AND (");
                } else {
                    strcat(sql, " AND ");
                }
                sprintf(buf, "uri NOT LIKE '%s%%'", escaped_forbidden);
                strcat(sql, buf);
                free(escaped_forbidden);
                first_forbidden = 0;
            }
        }
        if (!first_forbidden) {
            strcat(sql, ")");
        }
    }
    cJSON_Delete(forbiddenURI);
    cJSON_Delete(acpiList);

    if ((pjson = cJSON_GetObjectItem(fc, "ops"))) {
        acpiList = getNoPermAcopDiscovery(o2pt, rt->cb, pjson->valueint);
        forbiddenURI = getForbiddenUri(acpiList);
        if (forbiddenURI && cJSON_GetArraySize(forbiddenURI) > 0) {
            int first_forbidden = 1;
            cJSON_ArrayForEach(ptr, forbiddenURI) {
                if (cJSON_IsString(ptr)) {
                    char *escaped_forbidden = pg_escape_string_value(cJSON_GetStringValue(ptr));
                    if (first_forbidden) {
                        strcat(sql, " AND (");
                    } else {
                        strcat(sql, " AND ");
                    }
                    sprintf(buf, "uri NOT LIKE '%s%%'", escaped_forbidden);
                    strcat(sql, buf);
                    free(escaped_forbidden);
                    first_forbidden = 0;
                }
            }
            if (!first_forbidden) {
                strcat(sql, ")");
            }
        }
        cJSON_Delete(forbiddenURI);
        cJSON_Delete(acpiList);
    }

    // Add ordering and limit
    if (DEFAULT_DISCOVERY_SORT == SORT_DESC) {
        strcat(sql, " ORDER BY id DESC");
    } else {
        strcat(sql, " ORDER BY id ASC");
    }

    if ((pjson = cJSON_GetObjectItem(fc, "lim"))) {
        int limit = pjson->valueint > DEFAULT_DISCOVERY_LIMIT ? DEFAULT_DISCOVERY_LIMIT + 1 : pjson->valueint + 1;
        sprintf(buf, " LIMIT %d", limit);
        strcat(sql, buf);
    } else {
        sprintf(buf, " LIMIT %d", DEFAULT_DISCOVERY_LIMIT + 1);
        strcat(sql, buf);
    }

    if ((pjson = cJSON_GetObjectItem(fc, "ofst"))) {
        sprintf(buf, " OFFSET %d", pjson->valueint);
        strcat(sql, buf);
    }

    strcat(sql, ";");
    logger("DB", LOG_LEVEL_DEBUG, "Filter SQL: %s", sql);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed filter query: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_uri);
        pg_unlock();
        return json;
    }

    int rows = PQntuples(res);
    for (int row = 0; row < rows; row++) {
        cJSON *pjson = cJSON_CreateObject();
        char *rn = PQgetvalue(res, row, 0);
        char *ty_str = PQgetvalue(res, row, 1);
        char *val = PQgetvalue(res, row, 2);

        if (rn && strlen(rn) > 0) {
            cJSON_AddItemToObject(pjson, "name", cJSON_CreateString(rn));
            cJSON_AddItemToObject(pjson, "type", cJSON_CreateNumber(atoi(ty_str)));
            cJSON_AddItemToObject(pjson, "val", cJSON_CreateString(val));
            cJSON_AddItemToArray(json, pjson);
        } else {
            cJSON_Delete(pjson);
            break;
        }
    }

    PQclear(res);
    free(escaped_uri);
    pg_unlock();
    return json;
}

bool db_check_cin_rn_dup(char *rn, char *pi)
{
    if (!rn || !pi) return false;
    
    char sql[1024] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return false;
    }
    
    char *escaped_rn = pg_escape_string_value(rn);
    char *escaped_pi = pg_escape_string_value(pi);
    
    sprintf(sql, "SELECT * FROM general WHERE rn='%s' AND pi='%s';", escaped_rn, escaped_pi);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Query failed: %s", PQerrorMessage(conn));
        PQclear(res);
        free(escaped_rn);
        free(escaped_pi);
        pg_unlock();
        return false;
    }
    
    bool result = (PQntuples(res) > 0);
    PQclear(res);
    free(escaped_rn);
    free(escaped_pi);
    pg_unlock();
    return result;
}

bool do_uri_exist(cJSON *list, char *uri)
{
    char *ptr = NULL;
    int lsize = cJSON_GetArraySize(list);
    for (int i = 0; i < lsize; i++)
    {
        ptr = cJSON_GetArrayItem(list, i)->valuestring;
        if (!strcmp(ptr, uri))
        {
            return true;
        }
    }
    return false;
}

cJSON *getForbiddenUri(cJSON *acp_list)
{
    cJSON *result = cJSON_CreateArray();
    
    if (!acp_list || cJSON_GetArraySize(acp_list) == 0) {
        return result;
    }

    char sql[2048] = {0};
    PGresult *res;
    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return result;
    }
    cJSON *ptr = NULL;

    strcat(sql, "SELECT uri FROM general WHERE ");
    
    int first = 1;
    cJSON_ArrayForEach(ptr, acp_list) {
        if (cJSON_IsString(ptr)) {
            if (!first) {
                strcat(sql, " OR ");
            }
            
            char *escaped_acp = pg_escape_string_value(cJSON_GetStringValue(ptr));
            char condition[512];
            sprintf(condition, "acpi LIKE '%%\"%s\"%%'", escaped_acp);
            strcat(sql, condition);
            free(escaped_acp);
            first = 0;
        }
    }
    strcat(sql, ";");
    
    logger("DB", LOG_LEVEL_DEBUG, "getForbiddenUri SQL: %s", sql);
    
    res = PQexec(conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select in getForbiddenUri: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return result;
    }

    int rows = PQntuples(res);
    for (int row = 0; row < rows; row++) {
        char *uri = PQgetvalue(res, row, 0);
        if (uri && strlen(uri) > 0) {
            cJSON_AddItemToArray(result, cJSON_CreateString(uri));
        }
    }

    PQclear(res);
    pg_unlock();
    return result;
}

int db_store_fcnt_custom_attributes(const char *ri, cJSON *customAttrs)
{
    if (!ri || !customAttrs) {
        return 0;
    }

    char *json_str = cJSON_PrintUnformatted(customAttrs);
    if (!json_str) {
        return 0;
    }

    char *escaped_json = pg_escape_string_value(json_str);
    free(json_str);

    if (!escaped_json) {
        return 0;
    }

    char sql[4096] = {0};
    sprintf(sql, "UPDATE fcnt SET custom_attrs = '%s'::jsonb WHERE id = (SELECT id FROM general WHERE ri = '%s');",
            escaped_json, ri);

    logger("DB", LOG_LEVEL_DEBUG, "db_store_fcnt_custom_attributes SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to store FCNT custom attributes: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_json);
        return 0;
    }
    PQclear(res);

    sprintf(sql, "UPDATE fcin SET custom_attrs = '%s'::jsonb WHERE id = (SELECT id FROM general WHERE ri = '%s');",
            escaped_json, ri);

    logger("DB", LOG_LEVEL_DEBUG, "db_store_fcnt_custom_attributes SQL (FCIN): %s", sql);

    res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to store FCIN custom attributes: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_json);
        return 0;
    }

    PQclear(res);

    sprintf(sql, "UPDATE fcntA SET custom_attrs = '%s'::jsonb WHERE id = (SELECT id FROM general WHERE ri = '%s');",
            escaped_json, ri);

    logger("DB", LOG_LEVEL_DEBUG, "db_store_fcnt_custom_attributes SQL (FCNTA): %s", sql);

    res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to store FCNTA custom attributes: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_json);
        return 0;
    }

    PQclear(res);
    free(escaped_json);
    return 1;
}

int db_update_fcnt_custom_attributes(const char *ri, cJSON *customAttrs)
{
    return db_store_fcnt_custom_attributes(ri, customAttrs);
}

cJSON *db_get_fcnt_custom_attributes(const char *ri)
{
    if (!ri) {
        return NULL;
    }

    char sql[1024] = {0};
    sprintf(sql, "SELECT COALESCE(fcnt.custom_attrs, fcin.custom_attrs, fcntA.custom_attrs) AS custom_attrs FROM general LEFT JOIN fcnt ON general.id = fcnt.id LEFT JOIN fcin ON general.id = fcin.id LEFT JOIN fcntA ON general.id = fcntA.id WHERE general.ri = '%s';", ri);

    logger("DB", LOG_LEVEL_DEBUG, "db_get_fcnt_custom_attributes SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to get FCNT/FCIN custom attributes: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        return NULL;
    }

    int rows = PQntuples(res);
    if (rows == 0) {
        PQclear(res);
        return NULL;
    }

    char *json_str = PQgetvalue(res, 0, 0);
    if (!json_str || strlen(json_str) == 0 || strcmp(json_str, "null") == 0) {
        PQclear(res);
        return NULL;
    }

    cJSON *customAttrs = cJSON_Parse(json_str);
    PQclear(res);

    return customAttrs;
}


// FCIN related functions
int db_delete_one_fcin_mni(RTNode *fcnt)
{
    logger("DB", LOG_LEVEL_DEBUG, "db_delete_one_fcin_mni called");
    if (!fcnt) {
        logger("DB", LOG_LEVEL_ERROR, "FCNT rtnode is NULL");
        return -1;
    }

    char *pi = get_ri_rtnode(fcnt);
    if (!pi) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from FCNT rtnode");
        return -1;
    }

    char sql[512] = {0};
    char *escaped_pi = pg_escape_string_value(pi);

    sprintf(sql, "SELECT general.id, fcin.cs FROM general "
                 "LEFT JOIN fcin ON general.id = fcin.id "
                 "WHERE general.pi='%s' AND general.ty=58 "
                 "ORDER BY fcin.st ASC LIMIT 1", escaped_pi);

    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to select oldest FCIN: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_ERROR, "No FCIN found to delete");
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    char *fcin_id = PQgetvalue(res, 0, 0);
    int deleted_cs = atoi(PQgetvalue(res, 0, 1));
    char fcin_id_copy[64];
    strncpy(fcin_id_copy, fcin_id, sizeof(fcin_id_copy) - 1);
    fcin_id_copy[sizeof(fcin_id_copy) - 1] = '\0';
    PQclear(res);

    sprintf(sql, "DELETE FROM general WHERE id=%s", fcin_id_copy);
    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to delete oldest FCIN: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    PQclear(res);
    free(escaped_pi);
    logger("DB", LOG_LEVEL_DEBUG, "Successfully deleted oldest FCIN with cs=%d", deleted_cs);
    return deleted_cs;
}

int db_delete_one_fcin_mbs(RTNode *fcnt)
{
    logger("DB", LOG_LEVEL_DEBUG, "db_delete_one_fcin_mbs called");
    if (!fcnt) {
        logger("DB", LOG_LEVEL_ERROR, "FCNT rtnode is NULL");
        return -1;
    }

    char *pi = get_ri_rtnode(fcnt);
    if (!pi) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from FCNT rtnode");
        return -1;
    }

    char sql[512] = {0};
    char *escaped_pi = pg_escape_string_value(pi);

    sprintf(sql, "SELECT general.id, fcin.cs FROM general "
                 "LEFT JOIN fcin ON general.id = fcin.id "
                 "WHERE general.pi='%s' AND general.ty=58 "
                 "ORDER BY fcin.st ASC LIMIT 1", escaped_pi);

    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to select oldest FCIN: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_ERROR, "No FCIN found to delete");
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    char *fcin_id = PQgetvalue(res, 0, 0);
    int deleted_cs = atoi(PQgetvalue(res, 0, 1));
    char fcin_id_copy[64];
    strncpy(fcin_id_copy, fcin_id, sizeof(fcin_id_copy) - 1);
    fcin_id_copy[sizeof(fcin_id_copy) - 1] = '\0';
    PQclear(res);

    sprintf(sql, "DELETE FROM general WHERE id=%s", fcin_id_copy);
    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to delete oldest FCIN: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    PQclear(res);
    free(escaped_pi);
    logger("DB", LOG_LEVEL_DEBUG, "Successfully deleted oldest FCIN with cs=%d", deleted_cs);
    return deleted_cs;
}

int db_get_fcin_cbs_cni(RTNode *fcnt, int *out_cbs, int *out_cni)
{
    logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_cbs_cni called");
    if (!fcnt || !out_cbs || !out_cni) return -1;

    char *pi = get_ri_rtnode(fcnt);
    if (!pi) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from FCNT rtnode");
        return -1;
    }

    char sql[512] = {0};
    char *escaped_pi = pg_escape_string_value(pi);

    sprintf(sql, "SELECT COUNT(*), COALESCE(SUM(fcin.cs), 0) FROM general "
                 "LEFT JOIN fcin ON general.id = fcin.id "
                 "WHERE general.pi='%s' AND general.ty=58", escaped_pi);

    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed to get FCIN count/sum: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return -1;
    }

    if (PQntuples(res) > 0) {
        *out_cni = atoi(PQgetvalue(res, 0, 0));
        *out_cbs = atoi(PQgetvalue(res, 0, 1));
        PQclear(res);
        free(escaped_pi);
        logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_cbs_cni: cni=%d, cbs=%d", *out_cni, *out_cbs);
        return 0;
    } else {
        PQclear(res);
        free(escaped_pi);
        logger("DB", LOG_LEVEL_ERROR, "Failed to get FCIN count/sum");
        return -1;
    }
}

RTNode *db_get_fcin_rtnode_list(RTNode *rtnode)
{
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_fcin_rtnode_list");

    if (!rtnode) {
        logger("DB", LOG_LEVEL_ERROR, "Parent rtnode is NULL");
        return NULL;
    }

    char sql[1024] = {0};
    char *pi = get_ri_rtnode(rtnode);

    if (!pi) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from parent rtnode");
        return NULL;
    }

    char *escaped_pi = pg_escape_string_value(pi);
    sprintf(sql, "SELECT * FROM general, fcin WHERE general.pi='%s' AND general.ty=58 AND general.id = fcin.id ORDER BY fcin.st ASC;", escaped_pi);

    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    PGresult *res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return NULL;
    }

    int rows = PQntuples(res);
    if (rows == 0) {
        logger("DB", LOG_LEVEL_DEBUG, "No FCIN found for parent: %s", pi);
        PQclear(res);
        free(escaped_pi);
        return NULL;
    }

    RTNode *head = NULL, *rtnode_ptr = NULL;
    cJSON *arr;

    for (int row = 0; row < rows; row++) {
        cJSON *json = cJSON_CreateObject();
        int cols = PQnfields(res);

        for (int col = 0; col < cols; col++) {
            char *colname = PQfname(res, col);
            char *value = PQgetvalue(res, row, col);

            if (strcmp(colname, "id") == 0) continue;

            if (value && strlen(value) > 0) {
                // Try to parse as JSON first
                arr = cJSON_Parse(value);
                if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                    cJSON_AddItemToObject(json, colname, arr);
                } else {
                    // Check if it's a number
                    char *endptr;
                    long num = strtol(value, &endptr, 10);
                    if (*endptr == '\0') {
                        cJSON_AddNumberToObject(json, colname, num);
                    } else {
                        cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                    }
                    cJSON_Delete(arr);
                }
            }
        }

        // Create RTNode and add to list
        if (!head) {
            head = create_rtnode(json, RT_FCIN);
            rtnode_ptr = head;
        } else {
            rtnode_ptr->sibling_right = create_rtnode(json, RT_FCIN);
            rtnode_ptr->sibling_right->sibling_left = rtnode_ptr;
            rtnode_ptr = rtnode_ptr->sibling_right;
        }
    }

    PQclear(res);
    free(escaped_pi);
    return head;
}

cJSON *db_get_fcin_laol(RTNode *parent_rtnode, int laol)
{
    logger("DB", LOG_LEVEL_DEBUG, "call db_get_fcin_laol, laol=%d", laol);

    if (!parent_rtnode) {
        logger("DB", LOG_LEVEL_ERROR, "Parent rtnode is NULL");
        return NULL;
    }

    char sql[1024] = {0};
    char *ord = NULL;
    PGresult *res;
    cJSON *json, *arr;

    // Determine order (Latest: DESC, Oldest: ASC)
    switch (laol) {
    case 0:
        ord = "DESC";
        break;
    case 1:
        ord = "ASC";
        break;
    default:
        logger("DB", LOG_LEVEL_DEBUG, "Invalid la ol flag");
        return NULL;
    }

    char *parent_ri = get_ri_rtnode(parent_rtnode);
    if (!parent_ri) {
        logger("DB", LOG_LEVEL_ERROR, "Cannot get RI from parent rtnode");
        return NULL;
    }

    char *escaped_pi = pg_escape_string_value(parent_ri);
    sprintf(sql, "SELECT * FROM general, fcin WHERE general.pi='%s' AND general.ty=58 AND general.id = fcin.id ORDER BY fcin.st %s LIMIT 1;", escaped_pi, ord);

    logger("DB", LOG_LEVEL_DEBUG, "SQL: %s", sql);

    res = PQexec(pg_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "Failed select: %s", PQerrorMessage(pg_conn));
        PQclear(res);
        free(escaped_pi);
        return NULL;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_DEBUG, "No FCIN found for parent: %s", parent_ri);
        PQclear(res);
        free(escaped_pi);
        return NULL;
    }

    char *result_rn = PQgetvalue(res, 0, PQfnumber(res, "rn"));
    char *result_ct = PQgetvalue(res, 0, PQfnumber(res, "ct"));
    char *result_id = PQgetvalue(res, 0, PQfnumber(res, "id"));
    logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_laol returned: rn='%s', ct='%s', id='%s', order=%s", result_rn, result_ct, result_id, ord);

    json = cJSON_CreateObject();
    int cols = PQnfields(res);

    for (int col = 0; col < cols; col++) {
        char *colname = PQfname(res, col);
        char *value = PQgetvalue(res, 0, col);

        if (strcmp(colname, "id") == 0) continue;
        if (strcmp(colname, "custom_attrs") == 0) continue;

        if (value && strlen(value) > 0) {
            // Try to parse as JSON first
            arr = cJSON_Parse(value);
            if (arr && (arr->type == cJSON_Array || arr->type == cJSON_Object)) {
                cJSON_AddItemToObject(json, colname, arr);
            } else {
                // Check if it's a number
                char *endptr;
                long num = strtol(value, &endptr, 10);
                if (*endptr == '\0') {
                    cJSON_AddNumberToObject(json, colname, num);
                } else {
                    cJSON_AddItemToObject(json, colname, cJSON_CreateString(value));
                }
                cJSON_Delete(arr);
            }
        }
    }

    PQclear(res);
    free(escaped_pi);

    cJSON *ri_obj = cJSON_GetObjectItem(json, "ri");
    logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_laol: ri_obj = %s", ri_obj ? (cJSON_IsString(ri_obj) ? ri_obj->valuestring : "NOT_STRING") : "NULL");
    if (ri_obj && cJSON_IsString(ri_obj))
    {
        cJSON *customAttrs = db_get_fcnt_custom_attributes(ri_obj->valuestring);
        logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_laol: customAttrs = %s", customAttrs ? "EXISTS" : "NULL");
        if (customAttrs)
        {
            char *debug_str = cJSON_PrintUnformatted(customAttrs);
            logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_laol: customAttrs content = %s", debug_str);
            free(debug_str);
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, customAttrs)
            {
                if (item->string)
                {
                    logger("DB", LOG_LEVEL_DEBUG, "db_get_fcin_laol: Adding custom attr: %s", item->string);
                    cJSON_AddItemToObject(json, item->string, cJSON_Duplicate(item, 1));
                }
            }
            cJSON_Delete(customAttrs);
        }
    }

    return json;
}



cJSON *db_get_tsi_laol(RTNode *parent_rtnode, int laol)
{
    logger("DB", LOG_LEVEL_DEBUG, "[DB] db_get_tsi_laol called");

    if (!parent_rtnode) return NULL;

    char sql[1024] = {0};
    const char *ord = (laol == 0) ? "DESC" : "ASC";
    PGresult *res;
    cJSON *json = NULL;

    char *parent_ri = get_ri_rtnode(parent_rtnode);
    if (!parent_ri) {
        logger("DB", LOG_LEVEL_ERROR, "Parent RI is NULL");
        return NULL;
    }

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }

    char *escaped_parent_ri = pg_escape_string_value(parent_ri);
    snprintf(sql, sizeof(sql),
        "SELECT * FROM general, tsi "
        "WHERE general.pi='%s' AND general.id = tsi.id AND general.ty = %d "
        "ORDER BY general.ct %s, general.id %s LIMIT 1;",
        escaped_parent_ri, RT_TSI, ord, ord
    );
    free(escaped_parent_ri);

    res = PQexec(conn, sql);

    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        logger("DB", LOG_LEVEL_ERROR, "DB Select Failed: %s", PQerrorMessage(conn));
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    if (PQntuples(res) == 0) {
        logger("DB", LOG_LEVEL_DEBUG, "No TimeSeriesInstance found");
        PQclear(res);
        pg_unlock();
        return NULL;
    }

    json = cJSON_CreateObject();
    int cols = PQnfields(res);

    for (int col = 0; col < cols; col++) {
        char *colname = PQfname(res, col);
        char *value = PQgetvalue(res, 0, col);

        if (strcmp(colname, "id") == 0) continue;
        if (!value || strlen(value) == 0) continue;

        if (strcmp(colname, "ty") == 0 || strcmp(colname, "cs") == 0 ||
            strcmp(colname, "st") == 0 || strcmp(colname, "mni") == 0 ||
            strcmp(colname, "snr") == 0 || strcmp(colname, "cni") == 0 ||
            strcmp(colname, "cbs") == 0 || strcmp(colname, "mbs") == 0 ||
            strcmp(colname, "pei") == 0 || strcmp(colname, "peid") == 0 ||
            strcmp(colname, "mdd") == 0 || strcmp(colname, "mdc") == 0 ) {
            // Note: PostgreSQL stores booleans as 't'/'f' sometimes; handle that for mdd.
            if (strcmp(colname, "mdd") == 0) {
                if (value[0] == 't' || value[0] == '1') cJSON_AddBoolToObject(json, colname, 1);
                else cJSON_AddBoolToObject(json, colname, 0);
            } else {
                cJSON_AddNumberToObject(json, colname, atoi(value));
            }
            continue;
        }

        if (value[0] == '{' || value[0] == '[') {
            cJSON *obj = cJSON_Parse(value);
            if (obj) {
                cJSON_AddItemToObject(json, colname, obj);
                continue;
            }
        }

        cJSON_AddStringToObject(json, colname, value);
    }

    PQclear(res);
    pg_unlock();

    logger("DB", LOG_LEVEL_DEBUG, "[DB] db_get_tsi_laol success");
    return json;
}

// ---------------------------------------------------------------------------
// TimeSeries / TimeSeriesInstance helper APIs (PostgreSQL)
// These are used by tsi.c / monitor.c to avoid embedding raw SQL there.
// ---------------------------------------------------------------------------

int db_tsi_get_count(const char *ts_ri)
{
    if (!ts_ri) return 0;
    int count = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT COUNT(*) FROM tsi JOIN general ON tsi.id = general.id WHERE general.pi = '%s';",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        count = atoi(PQgetvalue(r, 0, 0));
    }
    if (r) PQclear(r);
    pg_unlock();
    return count;
}

int db_tsi_get_max_snr(const char *ts_ri)
{
    if (!ts_ri) return 0;
    int max_snr = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT COALESCE(MAX(tsi.snr),0) FROM tsi JOIN general ON tsi.id = general.id WHERE general.pi = '%s';",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        max_snr = atoi(PQgetvalue(r, 0, 0));
    }
    if (r) PQclear(r);
    pg_unlock();
    return max_snr;
}

int db_tsi_get_min_snr(const char *ts_ri)
{
    if (!ts_ri) return 0;
    int min_snr = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT COALESCE(MIN(tsi.snr),0) FROM tsi JOIN general ON tsi.id = general.id WHERE general.pi = '%s';",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        min_snr = atoi(PQgetvalue(r, 0, 0));
    }
    if (r) PQclear(r);
    pg_unlock();
    return min_snr;
}

int db_tsi_check_snr_dup(const char *ts_ri, int snr)
{
    if (!ts_ri) return 0;
    int exists = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT 1 FROM tsi JOIN general ON tsi.id = general.id WHERE general.pi = '%s' AND tsi.snr = %d LIMIT 1;",
             escaped_ts_ri, snr);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        exists = 1;
    }
    if (r) PQclear(r);
    pg_unlock();
    return exists;
}

// Arrival time of the first data point: the general.ct of the instance with the
// lowest sequenceNr.
char *db_tsi_get_first_ct(const char *ts_ri)
{
    if (!ts_ri) return NULL;
    char *dgt = NULL;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT general.ct FROM tsi JOIN general ON tsi.id = general.id "
             "WHERE general.pi = '%s' "
             "ORDER BY tsi.snr ASC LIMIT 1;",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        char *v = PQgetvalue(r, 0, 0);
        if (v && strlen(v) > 0) dgt = strdup(v);
    }
    if (r) PQclear(r);
    pg_unlock();
    return dgt;
}

int db_ts_get_mdc(const char *ts_ri)
{
    if (!ts_ri) return 0;
    int v = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT COALESCE(mdc,0) FROM ts WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        v = atoi(PQgetvalue(r, 0, 0));
    }
    if (r) PQclear(r);
    pg_unlock();
    return v;
}

int db_ts_update_mdc(const char *ts_ri, int val)
{
    if (!ts_ri) return 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "UPDATE ts SET mdc = %d WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             val, escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    int ok = (r && PQresultStatus(r) == PGRES_COMMAND_OK);
    if (r) PQclear(r);
    pg_unlock();
    return ok;
}

int db_ts_update_mdc_with_mdlt(const char *ts_ri, int val, const char *time_str)
{
    if (!ts_ri || !time_str) return 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char *escaped_time = pg_escape_string_value(time_str);

    char sql[2048];
    snprintf(sql, sizeof(sql),
             "UPDATE ts SET mdc = %d, "
             "mdlt = COALESCE(mdlt::jsonb, '[]'::jsonb) || jsonb_build_array('%s') "
             "WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             val, escaped_time, escaped_ts_ri);

    free(escaped_ts_ri);
    free(escaped_time);

    PGresult *r = PQexec(conn, sql);
    int ok = (r && PQresultStatus(r) == PGRES_COMMAND_OK);
    if (r) PQclear(r);
    pg_unlock();
    return ok;
}

int db_clear_attribute(const char *ri, ResourceType ty, const char *attr)
{
    if (!ri || !attr) return 0;
    char *table_name = get_table_name(ty);
    if (!table_name) return 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ri = pg_escape_string_value(ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "UPDATE %s SET %s = NULL WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             table_name, attr, escaped_ri);
    free(escaped_ri);

    PGresult *r = PQexec(conn, sql);
    int ok = (r && PQresultStatus(r) == PGRES_COMMAND_OK);
    if (r) PQclear(r);
    pg_unlock();
    return ok;
}

int db_ts_clear_mdlt(const char *ts_ri)
{
    if (!ts_ri) return 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "UPDATE ts SET mdlt = NULL WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    int ok = (r && PQresultStatus(r) == PGRES_COMMAND_OK);
    if (r) PQclear(r);
    pg_unlock();
    return ok;
}

int db_general_update_lt(const char *ri, const char *lt)
{
    if (!ri || !lt) return 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ri = pg_escape_string_value(ri);
    char *escaped_lt = pg_escape_string_value(lt);

    char sql[512];
    snprintf(sql, sizeof(sql),
             "UPDATE general SET lt = '%s' WHERE ri = '%s';",
             escaped_lt, escaped_ri);

    free(escaped_ri);
    free(escaped_lt);

    PGresult *r = PQexec(conn, sql);
    int ok = (r && PQresultStatus(r) == PGRES_COMMAND_OK);
    if (r) PQclear(r);
    pg_unlock();
    return ok;
}

// Returns a newly-allocated string with the TS.mdlt JSON text (e.g., "[]" or "[...]")
// Caller must free(). Returns NULL on error.
char *db_ts_get_mdlt_json(const char *ts_ri)
{
    if (!ts_ri) return NULL;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return NULL;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT COALESCE(mdlt::text, '[]') FROM ts WHERE id = (SELECT id FROM general WHERE ri = '%s');",
             escaped_ts_ri);
    free(escaped_ts_ri);

    PGresult *r = PQexec(conn, sql);
    char *out = NULL;
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        const char *v = PQgetvalue(r, 0, 0);
        if (v) out = strdup(v);
    }
    if (r) PQclear(r);
    pg_unlock();
    return out;
}

// ---------------------------------------------------------------------------
// Backward-compatible wrappers expected by tsi.c / older dbmanager.h
// The linker errors indicated these symbols were declared but not defined.
// Implement them here by delegating to the newer helper APIs above.
// ---------------------------------------------------------------------------

int db_general_set_lt(const char *ri, const char *lt)
{
    return db_general_update_lt(ri, lt);
}

int db_ts_set_mdc_and_append_mdlt(const char *ts_ri, int mdc, const char *time_str)
{
    return db_ts_update_mdc_with_mdlt(ts_ri, mdc, time_str);
}

int db_tsi_check_dgt_dup(const char *ts_ri, const char *dgt)
{
    if (!ts_ri || !dgt) return 0;
    int exists = 0;

    pg_lock();
    PGconn *conn = get_pg_conn();
    if (!conn) {
        pg_unlock();
        return 0;
    }

    char *escaped_ts_ri = pg_escape_string_value(ts_ri);
    char *escaped_dgt   = pg_escape_string_value(dgt);

    char sql[1024];
    snprintf(sql, sizeof(sql),
             "SELECT 1 FROM tsi JOIN general ON tsi.id = general.id "
             "WHERE general.pi = '%s' AND tsi.dgt = '%s' LIMIT 1;",
             escaped_ts_ri, escaped_dgt);

    free(escaped_ts_ri);
    free(escaped_dgt);

    PGresult *r = PQexec(conn, sql);
    if (r && PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        exists = 1;
    }
    if (r) PQclear(r);

    pg_unlock();
    return exists;
}


/* db_get_descendants에서 사용되는 내부 함수들 */
static void fc_to_query(char *buf, int buf_size, const char* col, FcOp op, cJSON* val) {
    if (val == NULL) return; // 값이 없는 경우는 처리하지 않음
    if (cJSON_IsString(val)) {
        char *str = val->valuestring;
        if (strlen(val->valuestring) == 0) return; // 빈 문자열은 처리하지 않음
        char *escaped = pg_escape_string_value(str);
        switch (op) {
        case FC_OP_EQ:
            snprintf(buf, buf_size, "%s = '%s'", col, escaped);
            break;
        case FC_OP_CONTAINS:
            snprintf(buf, buf_size, "%s LIKE '%%%s%%'", col, escaped);
            break;
        case FC_OP_IN_ARRAY:
            snprintf(buf, buf_size, "%s LIKE '%%\"%s\"%%'", col, escaped);
            break;
        case FC_OP_STARTS_WITH:
            snprintf(buf, buf_size, "%s LIKE '%s%%'", col, escaped);
            break;
        case FC_OP_ENDS_WITH:
            snprintf(buf, buf_size, "%s LIKE '%%%s'", col, escaped);
            break;
        case FC_OP_EXISTS:
            snprintf(buf, buf_size, "%s IS NOT NULL", col);
            break;
        }
     } else if (cJSON_IsNumber(val)) {
        int num = (int)val->valuedouble;
        switch (op) {
        case FC_OP_EQ:
            snprintf(buf, buf_size, "%s = %d", col, num);
            break;
        case FC_OP_LT:
            snprintf(buf, buf_size, "%s < %d", col, num);
            break;
        case FC_OP_GT:
            snprintf(buf, buf_size, "%s > %d", col, num);
            break;
        case FC_OP_LE:
            snprintf(buf, buf_size, "%s <= %d", col, num);
            break;
        case FC_OP_GE:
            snprintf(buf, buf_size, "%s >= %d", col, num);
            break;
        }
    }
    return;
}

static bool has_res_specific_fc(cJSON *fc) {
    for (int i = 0; i < RES_FC_MAP_LEN; i++)
        if (cJSON_GetObjectItem(fc, RES_FC_MAP[i].short_name)) return true;
    return false;
}

static bool fc_needs_ty(int ty, int res_attrs[], int res_attrs_len) {
    for (int i = 0; i < res_attrs_len; i++) {
        if (RES_FC_MAP[res_attrs[i]].ty == ty) return true;
    }
    return false;
}

static int append_general_fc(oneM2MPrimitive *o2pt, char *sql, cJSON *fc, const char *esc_uri, bool is_discover) {
    char buf[512]; cJSON *p, *ptr;

    int and_flag = 1;
    FilterOperation fo_op = cJSON_GetNumberValue(cJSON_GetObjectItem(fc, "fo"));
    const char *fo_ops[4] = {"","AND", "OR", "XOR"};
    
    snprintf(buf, sizeof(buf), "WHERE uri LIKE '%s/%%'", esc_uri); // uri prefix 설정
    strcat(sql, buf);
    if (is_discover && cJSON_GetObjectItem(fc, "arp") == NULL) {
        append_forbidden(o2pt, sql, fc);
    }
    if (cJSON_GetObjectItem(fc, "arp")) {
        cJSON_DeleteItemFromObject(fc, "arp");
    }

    if (!fc) return and_flag;

    if ((p = cJSON_GetObjectItem(fc, "lvl"))) {
        sprintf(buf, " AND uri NOT LIKE '%s/%%", esc_uri);
        strcat(sql, buf);
        for (int i = 0; i < (int)p->valuedouble; i++) strcat(sql, "/%%");
        strcat(sql, "'");
    }

#define _APPEND_TIME(attr, col, op) \
    if ((p = cJSON_GetObjectItem(fc, attr))) { \
        char *_e = pg_escape_string_value(p->valuestring); \
        if (_e) { sprintf(buf, " %s " col " " op " '%s'", and_flag ? "AND (" : fo_ops[fo_op], _e); \
                  and_flag = 0; \
                  strcat(sql, buf); free(_e); } \
    }
    _APPEND_TIME("cra", "ct", ">")
    _APPEND_TIME("crb", "ct", "<=")
    _APPEND_TIME("exa", "et", ">")
    _APPEND_TIME("exb", "et", "<=")
    _APPEND_TIME("ms",  "lt", ">")
    _APPEND_TIME("us",  "lt", "<=")
#undef _APPEND_TIME

    /* Resource type filter */
    if ((p = cJSON_GetObjectItem(fc, "ty"))) {
        snprintf(buf, sizeof(buf), " %s (", and_flag ? "AND (" : fo_ops[fo_op]);
        and_flag = 0;
        strcat(sql, buf);
        if (cJSON_IsArray(p)) {
            int first = 1;
            cJSON_ArrayForEach(ptr, p) {
                if (!first) strcat(sql, " OR ");
                sprintf(buf, "ty = %d", (int)ptr->valuedouble);
                strcat(sql, buf); first = 0;
            }
        } else if (cJSON_IsNumber(p)) {
            sprintf(buf, "ty = %d", (int)p->valuedouble);
            strcat(sql, buf);
        }
        strcat(sql, ")");
    }

    /* Label filter */
    if ((p = cJSON_GetObjectItem(fc, "lbl"))) {
        snprintf(buf, sizeof(buf), " %s (", and_flag ? "AND (" : fo_ops[fo_op]);
        and_flag = 0;
        strcat(sql, buf);
        if (cJSON_IsArray(p)) {
            int first = 1;
            cJSON_ArrayForEach(ptr, p) {
                if (!first) strcat(sql, " OR ");
                char *e = pg_escape_string_value(cJSON_GetStringValue(ptr));
                if (e) { sprintf(buf, "lbl LIKE '%%\"%s\"%%'", e);
                         strcat(sql, buf); free(e); }
                first = 0;
            }
        } else if (cJSON_IsString(p)) {
            char *e = pg_escape_string_value(cJSON_GetStringValue(p));
            if (e) { sprintf(buf, "lbl LIKE '%%\"%s\"%%'", e);
                     strcat(sql, buf); free(e); }
        }
        strcat(sql, ")");
    }

    return and_flag;
}

static void append_res_fc(char *sql, cJSON *fc, int *res_attrs, int res_attrs_cnt, int and_flag) {
    char buf[512] = ""; cJSON *val;
    int map_idx;
    
    FilterOperation fo_op = cJSON_GetNumberValue(cJSON_GetObjectItem(fc, "fo"));
    const char *fo_ops[4] = {"","AND", "OR", "XOR"};

    int *needed_res_attrs = malloc(sizeof(int)*res_attrs_cnt);
    int needed_res_attrs_cnt = 0;

    for (int i = 0; i < res_attrs_cnt; i++) {
        int flag = 0;
        for (int j = 0; j < needed_res_attrs_cnt; j++) {
            // 같은 속성이 이미 추가되었다면
            if (strcmp(RES_FC_MAP[res_attrs[i]].short_name, RES_FC_MAP[needed_res_attrs[j]].short_name) == 0) {
                flag = 1;
                break;
            }
        }
        if (flag == 0) {
            needed_res_attrs[needed_res_attrs_cnt++] = res_attrs[i];
        }
    }

    for (int i = 0; i < needed_res_attrs_cnt; i++) {
        // 버퍼 초기화
        buf[0] = '\0';
        
        map_idx = needed_res_attrs[i];
        const char *attr = RES_FC_MAP[map_idx].short_name;
        const char *col = RES_FC_MAP[map_idx].col;
        FcOp op = RES_FC_MAP[map_idx].fcop;
        if (and_flag) {
            snprintf(buf, sizeof(buf), " AND (");
            and_flag = 0;
        }
        else {
            snprintf(buf, sizeof(buf), " %s ", fo_ops[fo_op]);
        }
        strcat(sql, buf);

        if ((val = cJSON_GetObjectItem(fc, attr))) {
            // "con 연산자는 와일드 카드 *을 지원"
            if (!strcmp(attr, "con") || !strcmp(attr, "lnk")) {
                char *str = cJSON_GetStringValue(val);
                for (int i = 0; i < str[i] != '\0'; i++) {
                    if (str[i] == '*') str[i] = '%';
                }
                op = FC_OP_CONTAINS;
            }
            fc_to_query(buf, sizeof(buf), col, op, val);
            strcat(sql, buf);
        }
    }

    if (!and_flag) {
        strcat(sql, ")");
    }

    free(needed_res_attrs);
    return;
}

static void append_forbidden(oneM2MPrimitive *o2pt, char *sql, cJSON *fc) {
    // Keep PostgreSQL discovery filtering aligned with the SQLite backend:
    // exclude subtrees whose ACPs do not grant discovery privileges.
    char buf[512];
    cJSON *ptr, *pjson;
    cJSON *acpiList = getNonDiscoverableAcp(o2pt, rt->cb);
    cJSON *forbiddenURI = getForbiddenUri(acpiList);
    if (forbiddenURI && cJSON_GetArraySize(forbiddenURI) > 0) {
        int first_forbidden = 1;
        cJSON_ArrayForEach(ptr, forbiddenURI) {
            if (cJSON_IsString(ptr)) {
                char *escaped_forbidden = pg_escape_string_value(cJSON_GetStringValue(ptr));
                if (first_forbidden) {
                    strcat(sql, " AND (");
                } else {
                    strcat(sql, " AND ");
                }
                sprintf(buf, "uri NOT LIKE '%s'", escaped_forbidden);
                strcat(sql, buf);
                free(escaped_forbidden);
                first_forbidden = 0;
            }
        }
        if (!first_forbidden) {
            strcat(sql, ")");
        }
    }
    cJSON_Delete(forbiddenURI);
    cJSON_Delete(acpiList);

    if ((pjson = cJSON_GetObjectItem(fc, "ops"))) {
        acpiList = getNoPermAcopDiscovery(o2pt, rt->cb, pjson->valueint);
        forbiddenURI = getForbiddenUri(acpiList);
        if (forbiddenURI && cJSON_GetArraySize(forbiddenURI) > 0) {
            int first_forbidden = 1;
            cJSON_ArrayForEach(ptr, forbiddenURI) {
                if (cJSON_IsString(ptr)) {
                    char *escaped_forbidden = pg_escape_string_value(cJSON_GetStringValue(ptr));
                    if (first_forbidden) {
                        strcat(sql, " AND (");
                    } else {
                        strcat(sql, " AND ");
                    }
                    sprintf(buf, "uri NOT LIKE '%s%%'", escaped_forbidden);
                    strcat(sql, buf);
                    free(escaped_forbidden);
                    first_forbidden = 0;
                }
            }
            if (!first_forbidden) {
                strcat(sql, ")");
            }
        }
        cJSON_Delete(forbiddenURI);
        cJSON_Delete(acpiList);
    }
}

static cJSON *row_to_cjson_object(PGresult *res, int row) {
    cJSON *obj = cJSON_CreateObject();
    int ncols = PQnfields(res);
    char *colname, *value;
    for (int col = 0; col < ncols; col++) {
        colname = PQfname(res, col);
        if (strcmp(colname, "id") == 0) continue;

        value = PQgetvalue(res, row, col);
        if (!value || strlen(value) == 0) continue;

        cJSON *parsed = cJSON_Parse(value);
        if (parsed && (parsed->type == cJSON_Array || parsed->type == cJSON_Object)) {
            cJSON_AddItemToObject(obj, colname, parsed);
        } else {
            cJSON_Delete(parsed);
            char *endptr;
            long num = strtol(value, &endptr, 10);
            if (*endptr == '\0') {
                if (strcmp(colname, "fcied") == 0)
                    cJSON_AddBoolToObject(obj, colname, (int)num);
                else
                    cJSON_AddNumberToObject(obj, colname, num);
            } else {
                cJSON_AddStringToObject(obj, colname, value);
            }
        }

        if (strcmp(colname, "obj") == 0) {
            cJSON *child = parsed ? parsed->child : NULL;
            cJSON *next_node = NULL;

            while (child != NULL) {
                next_node = child->next;

                if (cJSON_IsString(child)) {
                    cJSON *real_obj = cJSON_Parse(child->valuestring);
                    
                    if (real_obj && (real_obj->type == cJSON_Array || real_obj->type == cJSON_Object)) {
                        const char *key_name = child->string; 
                        cJSON_ReplaceItemInObjectCaseSensitive(parsed, key_name, real_obj);
                    }
                }
                child = next_node;
            }
        }

    }
    return obj;
}

static int get_res_specific_fc_attrs(cJSON *fc, int *out_attrs) {
    int count = 0;
    for (int i = 0; i < RES_FC_MAP_LEN; i++) {
        if (cJSON_GetObjectItem(fc, RES_FC_MAP[i].short_name)) {
            out_attrs[count++] = i;
        }
    }
    return count;
}
