// def mysql/_execute(R []char/utf32 #database, R []char/utf32 #statement, R []bit... #parameters) -> (W int64 #affected)
#include "kvlang_runtime.h"
#include "../sql.h"

static int mysql_execute(HostCall *call, MYSQL_STMT *statement) {
    uint64_t affected = mysql_stmt_affected_rows(statement);
    return affected > INT64_MAX ? -EOVERFLOW : put_integer(call, (int64_t)affected);
}

static int rwkernel_mysql_execute(HostCall *call) {
    return mysql_statement(call, false, mysql_execute);
}
