# 第5课：SQL 连接池 + RAII

---

## 一、为什么需要连接池

MySQL 连接（TCP 三次握手 + 认证握手）建立一次要几十到上百毫秒。如果每次请求都新建连接 → 响应慢 + MySQL 很快被打满。

连接池的思路：**提前创建好 N 个连接，用时借、用完还，不新建也不销毁。**

```
连接池初始化: 创建 10 个 MySQL 连接

请求来了 → GetConn() → 拿走一个空闲连接 → 用 → FreeConn() → 还回去
请求来了 → GetConn() → 拿走一个空闲连接 → 用 → FreeConn() → 还回去
请求来了 → GetConn() → 没空闲了 → 阻塞等待
```

---

## 二、数据结构

```cpp
class SqlConnPool {
public:
    static SqlConnPool* Instance();    // 单例
    MYSQL* GetConn();                  // 借连接
    void FreeConn(MYSQL* conn);        // 还连接
    void Init(...);                    // 初始化连接池
    void ClosePool();                  // 关闭所有连接

private:
    int MAX_CONN_;                     // 最大连接数
    std::queue<MYSQL*> connQue_;       // 空闲连接队列
    std::mutex mtx_;                   // 互斥锁
    sem_t semId_;                      // 信号量（控制可用连接数）
};
```

---

## 三、核心函数

### 3.1 Init —— 创建连接

```cpp
void SqlConnPool::Init(const char* host, uint16_t port,
                       const char* user, const char* pwd,
                       const char* dbName, int connSize) {
    MAX_CONN_ = connSize;
    for(int i = 0; i < MAX_CONN_; i++) {
        MYSQL* conn = mysql_init(nullptr);           // ① 初始化连接对象
        conn = mysql_real_connect(conn, host, user, pwd, dbName, port, nullptr, 0);  // ② 连接
        connQue_.push(conn);                         // ③ 放入空闲队列
    }
    sem_init(&semId_, 0, MAX_CONN_);                 // ④ 初始化信号量
}
```

### 3.2 GetConn —— 借连接

```cpp
MYSQL* SqlConnPool::GetConn() {
    sem_wait(&semId_);              // ① 信号量 -1，减到 0 就阻塞等待
    std::lock_guard<std::mutex> locker(mtx_);
    MYSQL* conn = connQue_.front(); // ② 从队列取出
    connQue_.pop();
    return conn;
}
```

`sem_wait` 像停车场闸机：
- 有空位 → 放进去，位置数 -1
- 没空位 → 等着
- 有人归还 `FreeConn` → 位置数 +1 → 等待的被叫醒

### 3.3 FreeConn —— 还连接

```cpp
void SqlConnPool::FreeConn(MYSQL* conn) {
    std::lock_guard<std::mutex> locker(mtx_);
    connQue_.push(conn);             // ① 放回队列
    sem_post(&semId_);               // ② 信号量 +1，唤醒等待者
}
```

---

## 四、RAII 管理连接 —— SqlConnRAII

```cpp
class SqlConnRAII {
public:
    SqlConnRAII(MYSQL** sql, SqlConnPool* connpool) {
        *sql = connpool->GetConn();   // 构造时：借连接
        sql_ = *sql;
        connpool_ = connpool;
    }
    
    ~SqlConnRAII() {
        if(sql_) { connpool_->FreeConn(sql_); }  // 析构时：自动归还
    }
};
```

**RAII（Resource Acquisition Is Initialization）**：
资源获取即初始化。构造时拿到资源，析构时释放资源。不管中间怎么 return、抛异常，析构函数一定会执行。

```cpp
void handleRequest() {
    MYSQL* conn;
    SqlConnRAII raii(&conn, SqlConnPool::Instance());  // 借连接
    
    // ... 各种数据库操作 ... 
    // 哪怕这里抛异常，raii 析构时也会把连接还回去
    
}  // ← 离开作用域，自动归还连接
```

对比不用 RAII：

```cpp
void handleRequest() {
    MYSQL* conn = pool->GetConn();
    if(error) {
        // ❌ 忘了还！连接泄漏了
        return;
    }
    pool->FreeConn(conn);   // 正常路径要手动还
}
```

---

## 五、知识点清单

### 知识点1：`sem_t` —— POSIX 信号量

```cpp
#include <semaphore.h>

sem_t sem;
sem_init(&sem, 0, 10);    // 初始化，初始值 10
sem_wait(&sem);            // P 操作：值 -1，值=0 时阻塞
sem_post(&sem);            // V 操作：值 +1，唤醒等待者
sem_destroy(&sem);         // 销毁
```

和条件变量不同：条件变量需要配合 mutex，信号量自带计数功能。

### 知识点2：RAII 的核心思想

资源生命周期 = 对象生命周期。

| 不用 RAII | 用 RAII |
|-----------|---------|
| 手动 new / delete | unique_ptr / shared_ptr |
| 手动 GetConn / FreeConn | SqlConnRAII |
| 手动 fopen / fclose | ifstream（自动关） |
| 手动 lock / unlock | lock_guard（自动解锁） |

### 知识点3：`mysql_init` / `mysql_real_connect`

```cpp
MYSQL* mysql_init(nullptr);              // 分配并初始化 MYSQL 对象
MYSQL* mysql_real_connect(
    conn, host, user, pwd, db, port,     // 连接参数
    unix_socket, client_flag             // 通常传 nullptr, 0
);
```

---

## 六、需要掌握的程度

1. 为什么需要连接池而不是每次 new 连接？
2. 信号量和条件变量有什么区别？为什么这里用信号量？
3. RAII 是什么？SqlConnRAII 怎么保证连接不泄漏？
4. `GetConn` 和 `FreeConn` 各做了什么？
5. 不使用 RAII 会有什么问题？

---

## 七、练习任务

1. 精读 `code/pool/sqlconnpool.h`
2. 实现 `sqlconnpool.cpp`（Init、GetConn、FreeConn、ClosePool、GetFreeConnCount）
3. 编译通过
