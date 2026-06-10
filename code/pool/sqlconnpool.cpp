#include "sqlconnpool.h"

SqlConnPool* SqlConnPool::Instance() {
    static SqlConnPool pool;
    return &pool;
}

void SqlConnPool::Init(const char* host, uint16_t port,
                       const char* user, const char* pwd,
                       const char* dbName, int connSize) {
    MAX_CONN_ = connSize;
    for (int i = 0; i < MAX_CONN_; i++) {
        MYSQL* conn = mysql_init(nullptr);
        if (conn == nullptr) {
            LOG_ERROR("MySQL init error");
            continue;
        }
        conn = mysql_real_connect(conn, host, user, pwd, dbName, port, nullptr, 0);
        if (conn == nullptr) {
            LOG_ERROR("MySQL connect error");
            continue;
        }
        connQue_.push(conn);
    }
    sem_init(&semId_, 0, MAX_CONN_);
}

MYSQL* SqlConnPool::GetConn() {
    sem_wait(&semId_);
    std::lock_guard<std::mutex> locker(mtx_);
    MYSQL* conn = connQue_.front();
    connQue_.pop();
    return conn;
}

void SqlConnPool::FreeConn(MYSQL* conn) {
    std::lock_guard<std::mutex> locker(mtx_);
    connQue_.push(conn);
    sem_post(&semId_);
}

int SqlConnPool::GetFreeConnCount() {
    std::lock_guard<std::mutex> locker(mtx_);
    return connQue_.size();
}

void SqlConnPool::ClosePool() {
    std::lock_guard<std::mutex> locker(mtx_);
    while (!connQue_.empty()) {
        MYSQL* conn = connQue_.front();
        connQue_.pop();
        mysql_close(conn);
    }
    sem_destroy(&semId_);
}
