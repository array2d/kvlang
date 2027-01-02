// def sqlite/_execute(R []char/utf32 #database, R []char/utf32 #statement, R []bit... #parameters) -> (W int64 #affected)
#include "kvlang_runtime.h"
#include "../sql.h"

static int sqlite_execute(HostCall *call, sqlite3_stmt *statement) {
    if (sqlite3_step(statement) != SQLITE_DONE) return -EIO;
    return put_integer(call, sqlite3_changes64(sqlite3_db_handle(statement)));
}

static int rwkernel_sqlite_execute(HostCall *call) {
    return sqlite_statement(call, false, sqlite_execute);
}
