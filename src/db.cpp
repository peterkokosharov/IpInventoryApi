#include "db.h"
#include "config.h"

#include <iostream>
#include <stdexcept>

namespace
{
    struct Stmt
    {
        sqlite3_stmt* s = nullptr;
        Stmt() = default;
        explicit Stmt(sqlite3_stmt* p) : s(p) {}
        ~Stmt() { if (s) sqlite3_finalize(s); }
        Stmt(const Stmt&) = delete;
        Stmt& operator=(const Stmt&) = delete;
        Stmt(Stmt&& o) noexcept : s(o.s) { o.s = nullptr; }
        Stmt& operator=(Stmt&& o) noexcept { if (this != &o) { if (s) sqlite3_finalize(s); s = o.s; o.s = nullptr; } return *this; }
        operator sqlite3_stmt*() const { return s; }
    };

    void bindText(sqlite3_stmt* s, int idx, const std::string& v)
    {
        if (sqlite3_bind_text(s, idx, v.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK)
            throw std::runtime_error("sqlite bind_text failed");
    }
    void bindInt(sqlite3_stmt* s, int idx, int v)
    {
        if (sqlite3_bind_int(s, idx, v) != SQLITE_OK)
            throw std::runtime_error("sqlite bind_int failed");
    }

    Stmt prepare(sqlite3* db, const char* sql)
    {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK)
            throw std::runtime_error(std::string("sqlite prepare failed: ") + sqlite3_errmsg(db));
        return Stmt(s);
    }

    void stepDone(sqlite3* db, Stmt& st)
    {
        int rc = sqlite3_step(st.s);
        if (rc != SQLITE_DONE)
            throw std::runtime_error(std::string("sqlite step failed: ") + sqlite3_errmsg(db));
    }

    int stepRowOrDone(sqlite3* db, Stmt& st)
    {
        int rc = sqlite3_step(st.s);
        if (rc == SQLITE_ROW || rc == SQLITE_DONE) return rc;
        throw std::runtime_error(std::string("sqlite step failed: ") + sqlite3_errmsg(db));
    }

    std::string colText(sqlite3_stmt* s, int col)
    {
        const unsigned char* t = sqlite3_column_text(s, col);
        return t ? reinterpret_cast<const char*>(t) : std::string();
    }

    struct Tx
    {
        sqlite3* db;
        bool active = false;
        explicit Tx(sqlite3* d) : db(d)
        {
            char* err = nullptr;
            if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, &err) != SQLITE_OK)
            {
                std::string msg = err ? err : "begin failed";
                sqlite3_free(err);
                throw std::runtime_error("sqlite begin failed: " + msg);
            }
            active = true;
        }
        void commit()
        {
            if (!active) return;
            char* err = nullptr;
            if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, &err) != SQLITE_OK)
            {
                std::string msg = err ? err : "commit failed";
                sqlite3_free(err);
                throw std::runtime_error("sqlite commit failed: " + msg);
            }
            active = false;
        }
        ~Tx()
        {
            if (active)
            {
                char* err = nullptr;
                sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, &err);
                sqlite3_free(err);
            }
        }
    };

    bool inPool(sqlite3* db, const std::string& ip)
    {
        Stmt st = prepare(db, "SELECT COUNT(*) FROM ip_pool WHERE ip=?1");
        bindText(st, 1, ip);
        if (stepRowOrDone(db, st) != SQLITE_ROW) return false;
        return sqlite3_column_int(st, 0) > 0;
    }

    void releaseExpiredLocked(sqlite3* db, int ttlSeconds)
    {
        // Mark pool rows FREE where reservation expired.
        {
            Stmt st = prepare(db,
                "UPDATE ip_pool SET status='FREE' "
                "WHERE status='RESERVED' AND ip IN ("
                "  SELECT ip FROM ip_reservations WHERE reserved_at <= datetime('now', ?1))");
            bindText(st, 1, "-" + std::to_string(ttlSeconds) + " seconds");
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db,
                "DELETE FROM ip_reservations WHERE reserved_at <= datetime('now', ?1)");
            bindText(st, 1, "-" + std::to_string(ttlSeconds) + " seconds");
            stepDone(db, st);
        }
    }
}

Db::Db() : db(nullptr), ttlSeconds(config::reservationTtlSeconds())
{
    const std::string path = config::dbPath();
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK)
    {
        std::string msg = db ? sqlite3_errmsg(db) : "sqlite open failed";
        if (db) sqlite3_close(db);
        db = nullptr;
        throw std::runtime_error("sqlite open failed: " + msg);
    }

    sqlite3_busy_timeout(db, 5000);
    exec("PRAGMA journal_mode=WAL");
    exec("PRAGMA synchronous=NORMAL");
    exec("PRAGMA foreign_keys=ON");
    initSchema();
}

Db::~Db()
{
    if (db) sqlite3_close(db);
}

void Db::exec(const char* sql)
{
    char* err = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK)
    {
        std::string msg = err ? err : "sqlite exec failed";
        sqlite3_free(err);
        throw std::runtime_error(std::string("sqlite exec failed: ") + msg);
    }
}

void Db::initSchema()
{
    exec(
        "CREATE TABLE IF NOT EXISTS ip_pool ("
        "  ip TEXT PRIMARY KEY,"
        "  ip_type TEXT NOT NULL CHECK (ip_type IN ('IPv4','IPv6')),"
        "  status TEXT NOT NULL DEFAULT 'FREE' CHECK (status IN ('FREE','RESERVED','ASSIGNED'))"
        ");"
    );
    exec(
        "CREATE TABLE IF NOT EXISTS ip_reservations ("
        "  ip TEXT NOT NULL REFERENCES ip_pool(ip),"
        "  service_id TEXT NOT NULL,"
        "  reserved_at TEXT NOT NULL DEFAULT (datetime('now')),"
        "  PRIMARY KEY (ip, service_id)"
        ");"
    );
    exec(
        "CREATE TABLE IF NOT EXISTS ip_assignments ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ip TEXT NOT NULL REFERENCES ip_pool(ip),"
        "  service_id TEXT NOT NULL,"
        "  assigned_at TEXT NOT NULL DEFAULT (datetime('now')),"
        "  active INTEGER NOT NULL DEFAULT 1"
        ");"
    );
    exec("CREATE UNIQUE INDEX IF NOT EXISTS ux_ip_assignments_active_ip ON ip_assignments(ip) WHERE active=1;");
    exec("CREATE INDEX IF NOT EXISTS ix_ip_reservations_service_id ON ip_reservations(service_id);");
    exec("CREATE INDEX IF NOT EXISTS ix_ip_assignments_service_id ON ip_assignments(service_id);");
    exec("CREATE INDEX IF NOT EXISTS ix_ip_pool_status_type ON ip_pool(status, ip_type);");
}

void Db::addIps(const std::vector<IpEntry>& ips)
{
    std::lock_guard<std::mutex> lock(mtx);
    Tx tx(db);
    Stmt st = prepare(db,
        "INSERT OR IGNORE INTO ip_pool(ip, ip_type, status) VALUES(?1, ?2, 'FREE')");
    for (const auto& entry : ips)
    {
        sqlite3_reset(st.s);
        sqlite3_clear_bindings(st.s);
        bindText(st, 1, entry.first);
        bindText(st, 2, entry.second);
        stepDone(db, st);
    }
    tx.commit();
}

std::vector<IpEntry> Db::reserveIps(const std::string& serviceId, const std::string& type)
{
    std::lock_guard<std::mutex> lock(mtx);
    std::vector<IpEntry> result;
    std::vector<std::string> wanted;
    if (type == "IPv4" || type == "Both") wanted.push_back("IPv4");
    if (type == "IPv6" || type == "Both") wanted.push_back("IPv6");

    Tx tx(db);
    releaseExpiredLocked(db, ttlSeconds);

    for (const std::string& t : wanted)
    {
        // Idempotency: already reserved for this serviceId?
        bool have = false;
        {
            Stmt st = prepare(db,
                "SELECT p.ip FROM ip_reservations r "
                "JOIN ip_pool p ON p.ip = r.ip "
                "WHERE r.service_id=?1 AND p.ip_type=?2 AND p.status='RESERVED' "
                "ORDER BY p.ip");
            bindText(st, 1, serviceId);
            bindText(st, 2, t);
            while (stepRowOrDone(db, st) == SQLITE_ROW)
            {
                result.push_back(IpEntry(colText(st, 0), t));
                have = true;
            }
        }
        if (have) continue;

        // Take one free IP of this type.
        std::string ip;
        {
            Stmt st = prepare(db,
                "SELECT ip FROM ip_pool WHERE status='FREE' AND ip_type=?1 ORDER BY ip LIMIT 1");
            bindText(st, 1, t);
            if (stepRowOrDone(db, st) != SQLITE_ROW)
                throw BusinessError(BusinessError::Kind::Conflict, "2001", "No available IPs");
            ip = colText(st, 0);
        }

        {
            Stmt st = prepare(db, "UPDATE ip_pool SET status='RESERVED' WHERE ip=?1");
            bindText(st, 1, ip);
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db, "DELETE FROM ip_reservations WHERE ip=?1");
            bindText(st, 1, ip);
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db,
                "INSERT INTO ip_reservations(ip, service_id, reserved_at) VALUES(?1, ?2, datetime('now'))");
            bindText(st, 1, ip);
            bindText(st, 2, serviceId);
            stepDone(db, st);
        }
        result.push_back(IpEntry(ip, t));
    }

    tx.commit();
    return result;
}

void Db::assignIps(const std::string& serviceId, const std::vector<std::string>& ips)
{
    std::lock_guard<std::mutex> lock(mtx);
    Tx tx(db);
    releaseExpiredLocked(db, ttlSeconds);

    for (const std::string& ip : ips)
    {
        int count = 0;
        {
            Stmt st = prepare(db,
                "SELECT COUNT(*) FROM ip_reservations r "
                "JOIN ip_pool p ON p.ip = r.ip "
                "WHERE r.ip=?1 AND r.service_id=?2 AND p.status='RESERVED' "
                "AND r.reserved_at > datetime('now', ?3)");
            bindText(st, 1, ip);
            bindText(st, 2, serviceId);
            bindText(st, 3, "-" + std::to_string(ttlSeconds) + " seconds");
            if (stepRowOrDone(db, st) == SQLITE_ROW) count = sqlite3_column_int(st, 0);
        }

        if (count == 0)
        {
            if (!inPool(db, ip))
                throw BusinessError(BusinessError::Kind::NotFound, "3002", "IP not in pool: " + ip);
            throw BusinessError(BusinessError::Kind::Conflict, "3001",
                                "IP is not reserved for this serviceId (or the reservation expired): " + ip);
        }

        {
            Stmt st = prepare(db, "UPDATE ip_pool SET status='ASSIGNED' WHERE ip=?1");
            bindText(st, 1, ip);
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db,
                "INSERT INTO ip_assignments(ip, service_id, assigned_at, active) VALUES(?1, ?2, datetime('now'), 1)");
            bindText(st, 1, ip);
            bindText(st, 2, serviceId);
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db, "DELETE FROM ip_reservations WHERE ip=?1");
            bindText(st, 1, ip);
            stepDone(db, st);
        }
    }

    tx.commit();
}

void Db::terminateIps(const std::string& serviceId, const std::vector<std::string>& ips)
{
    std::lock_guard<std::mutex> lock(mtx);
    Tx tx(db);

    for (const std::string& ip : ips)
    {
        int count = 0;
        {
            Stmt st = prepare(db,
                "SELECT COUNT(*) FROM ip_assignments WHERE ip=?1 AND service_id=?2 AND active=1");
            bindText(st, 1, ip);
            bindText(st, 2, serviceId);
            if (stepRowOrDone(db, st) == SQLITE_ROW) count = sqlite3_column_int(st, 0);
        }

        if (count == 0)
        {
            if (!inPool(db, ip))
                throw BusinessError(BusinessError::Kind::NotFound, "3002", "IP not in pool: " + ip);
            throw BusinessError(BusinessError::Kind::Conflict, "4001",
                                "IP is not assigned to this serviceId: " + ip);
        }

        {
            Stmt st = prepare(db,
                "UPDATE ip_assignments SET active=0 WHERE ip=?1 AND service_id=?2 AND active=1");
            bindText(st, 1, ip);
            bindText(st, 2, serviceId);
            stepDone(db, st);
        }
        {
            Stmt st = prepare(db, "UPDATE ip_pool SET status='FREE' WHERE ip=?1");
            bindText(st, 1, ip);
            stepDone(db, st);
        }
    }

    tx.commit();
}

void Db::changeServiceId(const std::string& oldId, const std::string& newId)
{
    std::lock_guard<std::mutex> lock(mtx);
    Tx tx(db);
    releaseExpiredLocked(db, ttlSeconds);

    int assigned = 0;
    {
        Stmt st = prepare(db, "SELECT COUNT(*) FROM ip_assignments WHERE service_id=?1 AND active=1");
        bindText(st, 1, oldId);
        if (stepRowOrDone(db, st) == SQLITE_ROW) assigned = sqlite3_column_int(st, 0);
    }
    int reserved = 0;
    {
        Stmt st = prepare(db, "SELECT COUNT(*) FROM ip_reservations WHERE service_id=?1");
        bindText(st, 1, oldId);
        if (stepRowOrDone(db, st) == SQLITE_ROW) reserved = sqlite3_column_int(st, 0);
    }
    if (assigned == 0 && reserved == 0)
        throw BusinessError(BusinessError::Kind::NotFound, "6001",
                            "No IP is assigned or reserved for serviceIdOld");

    {
        Stmt st = prepare(db,
            "UPDATE ip_assignments SET service_id=?1 WHERE service_id=?2 AND active=1");
        bindText(st, 1, newId);
        bindText(st, 2, oldId);
        stepDone(db, st);
    }
    {
        Stmt st = prepare(db, "UPDATE ip_reservations SET service_id=?1 WHERE service_id=?2");
        bindText(st, 1, newId);
        bindText(st, 2, oldId);
        stepDone(db, st);
    }

    tx.commit();
}

std::vector<IpEntry> Db::getByService(const std::string& serviceId)
{
    std::lock_guard<std::mutex> lock(mtx);
    std::vector<IpEntry> result;
    Stmt st = prepare(db,
        "SELECT p.ip, p.ip_type FROM ip_pool p "
        "JOIN ip_assignments a ON a.ip=p.ip "
        "WHERE a.service_id=?1 AND a.active=1 ORDER BY p.ip");
    bindText(st, 1, serviceId);
    while (stepRowOrDone(db, st) == SQLITE_ROW)
    {
        result.push_back(IpEntry(colText(st, 0), colText(st, 1)));
    }
    return result;
}

void Db::releaseExpiredReservations()
{
    std::lock_guard<std::mutex> lock(mtx);
    Tx tx(db);
    releaseExpiredLocked(db, ttlSeconds);
    tx.commit();
}
