# TinyWebServer 技术文档

---

## 一、项目概述

TinyWebServer 是一个基于 **epoll + 线程池 + 非阻塞 IO** 的轻量级 C++ Web 服务器，支持 HTTP GET/POST 请求处理、用户登录注册、静态资源访问、长连接。

**技术栈**：C++14、epoll、多线程、mmap、MySQL、正则表达式、状态机

**代码规模**：约 1500 行，9 个模块，头文件 + 源文件共 18 个文件

---

## 二、整体架构

```
                        浏览器（客户端）
                             │  HTTP / TCP
                             ▼
┌────────────────────────────────────────────────────────────┐
│                       WebServer                             │
│                     （主控 + 事件循环）                        │
│                                                             │
│   ┌──────────┐   ┌──────────┐   ┌──────────┐              │
│   │ Epoller  │   │HeapTimer │   │ThreadPool│              │
│   │ epoll封装 │   │ 小根堆   │   │  线程池   │              │
│   └────┬─────┘   └────┬─────┘   └────┬─────┘              │
│        │              │              │                     │
│   ┌────▼──────────────▼──────────────▼─────┐              │
│   │              HttpConn                    │              │
│   │   read() → process() → write()         │              │
│   │                                          │              │
│   │   ┌─────────────┐  ┌──────────────┐     │              │
│   │   │ HttpRequest │  │ HttpResponse │     │              │
│   │   │  状态机解析  │  │  mmap零拷贝  │     │              │
│   │   └──────┬──────┘  └──────┬───────┘     │              │
│   │          │                │              │              │
│   │   ┌──────▼────────────────▼───────┐     │              │
│   │   │     Buffer（读写缓冲区）        │     │              │
│   │   │   readv / writev 分散读写      │     │              │
│   │   └───────────────────────────────┘     │              │
│   └─────────────────────────────────────────┘              │
│                                                             │
│   ┌──────────┐   ┌──────────┐   ┌──────────┐              │
│   │SqlConnPool│   │ BlockQueue│   │   Log   │              │
│   │ 数据库连接池│   │  阻塞队列  │   │ 日志系统 │              │
│   └──────────┘   └──────────┘   └──────────┘              │
└────────────────────────────────────────────────────────────┘
```

---

## 三、模块清单

| 序号 | 模块 | 文件 | 设计模式 | 核心功能 |
|------|------|------|----------|----------|
| 1 | Buffer | `buffer/buffer.h/.cpp` | 双指针 + 自动扩容 | 读写缓冲区，readv/writev |
| 2 | BlockQueue | `log/blockqueue.h` | 生产者-消费者 | 线程安全阻塞队列 |
| 3 | Log | `log/log.h/.cpp` | 单例 + 异步写 | 日志系统，支持同步/异步 |
| 4 | ThreadPool | `pool/threadpool.h` | 线程池 | 固定数量工作线程 |
| 5 | SqlConnPool | `pool/sqlconnpool.h/.cpp` | 单例 + RAII | MySQL 连接池 |
| 6 | HeapTimer | `timer/heaptimer.h/.cpp` | 小根堆 | 连接超时管理 |
| 7 | HttpRequest | `http/httprequest.h/.cpp` | 状态机 | HTTP 请求解析 |
| 8 | HttpResponse | `http/httpresponse.h/.cpp` | mmap | HTTP 响应生成 |
| 9 | WebServer | `server/webserver.h/.cpp` | Facade | 主控 + 事件循环 |

---

## 四、各模块设计

### 4.1 Buffer —— 自动扩容缓冲区

**数据结构**：
```
vector<char> + atomic<size_t> readPos_ + atomic<size_t> writePos_

内存布局:
  [已消费] [待读取] [空闲]
  ↑        ↑         ↑
  begin    readPos_  writePos_
```

**核心操作**：
- `ReadFd(fd)` → `readv` 分散读：一次系统调用读满 buffer 剩余空间 + 栈上 64KB extrabuf
- `WriteFd(fd)` → `write` 集中写：把 buffer 中数据发到 socket
- `MakeSpace_(len)` → 先整理（前移未读数据）后扩容（resize），优先回收已读空间

**优化点**：`readv` 省一次系统调用，`MakeSpace_` 先整理后扩容减少内存重分配

### 4.2 BlockQueue —— 阻塞队列

**数据结构**：`deque<T>` + `mutex` + 2 个 `condition_variable`

**两把条件变量**：
- `condProducer_`：队列满时生产者等待
- `condConsumer_`：队列空时消费者等待

**应用**：Log 异步模式中充当日志缓冲区，ThreadPool 不直接用（线程池自己管理队列和条件变量）

### 4.3 Log —— 日志系统

**两种模式**：

| 模式 | 条件 | 行为 |
|------|------|------|
| 同步 | `maxQueCapacity == 0` | `fputs` 直接写磁盘，调用线程阻塞 |
| 异步 | `maxQueCapacity > 0` | `push` 到 BlockQueue，后台线程写磁盘 |

**日志滚动**：
- 跨天 → 新文件 `YYYY_MM_DD.log`
- 单文件超过 50000 行 → 分页 `YYYY_MM_DD-N.log`

**宏接口**：`LOG_DEBUG/INFO/WARN/ERROR(format, ...)`，`do { } while(0)` 保证宏安全

### 4.4 ThreadPool —— 线程池

**数据结构**：`shared_ptr<Pool>` —— Pool 包含 `queue<function<void()>>` + `mutex` + `condition_variable` + `isClosed`

**关键设计**：
- 构造函数创建 N 个线程 → detach 运行
- 线程死循环：取任务 → unlock → 执行 → lock（执行时不持锁）
- `AddTask(T&& task)` → 万能引用 + forward 完美转发 → notify_one 唤醒单线程
- 析构：`isClosed = true` + `notify_all` → 所有线程退出

**为什么执行前解锁**：任务执行期间其他线程可以同时取任务、AddTask 也能加任务——不阻塞整个池

### 4.5 SqlConnPool —— 数据库连接池

**数据结构**：`queue<MYSQL*>` + `mutex` + `sem_t`

**同步原语选择**：使用信号量而非条件变量——"N 个可用连接，借 -1 还 +1"天然是 P/V 语义

**RAII 包装**：
```cpp
SqlConnRAII raii(&conn, SqlConnPool::Instance());
// 构造 = GetConn(), 析构 = FreeConn()
// 不管函数如何退出，连接一定归还
```

**为什么不用连接池**：MySQL 连接建立需要 TCP 握手 + 认证，几十到上百毫秒。预创建复用避免每次新建开销

### 4.6 HeapTimer —— 小根堆定时器

**数据结构**：
```
vector<TimerNode> heap_;          // 小根堆，堆顶 = 最早过期
unordered_map<int, size_t> ref_;  // fd → 堆下标（O(1) 查找）
```

**核心操作**：

| 操作 | 何时调用 | 行为 |
|------|----------|------|
| `add(fd, timeout, cb)` | 新连接 | 插入堆尾 → siftup |
| `adjust(fd, timeout)` | 数据活动 | 更新 expires → siftdown |
| `tick()` | 每次 epoll_wait 后 | 堆顶过期？回调 + pop |
| `doWork(fd)` | 连接关闭 | 按 fd 删节点 |

**为什么要 O(1) 找到堆顶**：10000 个连接，只需看最早过期的那个。堆顶没过期 = 全没过期

### 4.7 HttpRequest —— HTTP 请求解析

**状态机**：
```
REQUEST_LINE → HEADERS → (空行 + POST + Content-Length?) → BODY → FINISH
```

**解析工具**：
- `strstr` 找 `\r\n` 切行
- `std::regex` 解析请求行和请求头
- URL 解码：`%XX` 和 `+`

**POST 流程**：`ParseFromUrlencoded_` 按 `&` 拆分键值对 → 按 `=` 拆分 key/value → URL 解码 → `UserVerify` 查数据库

### 4.8 HttpResponse —— HTTP 响应生成

**MakeResponse 五步**：
```
① stat 检查文件 → 200 / 400 / 403 / 404
② ErrorHtml_ → 出错换路径
③ AddStateLine_ → "HTTP/1.1 200 OK\r\n"
④ AddHeader_  → Connection + Content-Type
⑤ AddContent_ → open + mmap + close + Content-Length
```

**零拷贝设计**：
- 响应行 + 响应头 → 拼在 `writeBuff_` 中
- 文件内容 → `mmap` 映射 page cache，不进用户态 buffer
- 发送时 `writev` 一次发出：`iov[0] = writeBuff_`，`iov[1] = mmap指针`

### 4.9 WebServer + Epoller —— 主控 + 事件驱动

**Epoller**：epoll 三件套的 C++ 封装。`epoll_create` → `epoll_ctl(ADD/MOD/DEL)` → `epoll_wait`

**事件循环**：
```
while (true) {
    epoll_wait(timeout)          → 等灯亮
    timer_->tick()               → 处理超时
    for each 就绪事件:
      门口灯亮 → DealListen_     → accept + AddClient_
      客人按铃 → DealRead_       → 线程池 → OnRead_ → process
      可以上菜 → DealWrite_      → 线程池 → OnWrite_ → writev
}
```

**EPOLLONESHOT 作用**：一个 fd 同一时刻只有一个线程处理。处理完需重新 `ModFd` 注册

**触发模式配置**：
| trigMode | listenFd | connFd |
|----------|----------|--------|
| 0 | LT | LT |
| 1 | LT | ET |
| 2 | ET | LT |
| 3 | ET | ET |

---

## 五、一个请求的完整生命周期

```
T0: 浏览器请求 http://localhost:8080/index.html

T1: TCP 三次握手 → ACCEPT 队列

T2: epoll_wait 返回，listenFd_ 灯亮

T3: 主线程 DealListen_()
    → accept() → fd = 42
    → AddClient_(42):
        users_[42].init(42, addr)     ← 登记花名册
        timer_->add(42, 60000, cb)    ← 上闹钟
        epoller_->AddFd(42, EPOLLIN)  ← 装按钮

T4: 浏览器发送 HTTP 请求

T5: epoll_wait 返回，fd=42 灯亮 (EPOLLIN)

T6: 主线程 DealRead_(&users_[42])
    → timer_->adjust(42, 60000)       ← 续命
    → threadpool_->AddTask(OnRead_)   ← 交给工作线程

T7: 工作线程 OnRead_(&users_[42])
    → HttpConn::read()
        → readBuff_.ReadFd(42)
            → readv(42, iov, 2)       ← 数据到 readBuff_
    → OnProcess(&users_[42])
        → process()
            → request_.parse(readBuff_)    ← 状态机解析
                REQUEST_LINE → "GET /index.html HTTP/1.1"
                HEADERS → "Host: localhost", "Connection: keep-alive"
                空行 → FINISH
            → response_.MakeResponse(writeBuff_)
                ① stat("./resources/index.html") → code=200
                ② ErrorHtml_ → 跳过
                ③ AddStateLine_ → "HTTP/1.1 200 OK\r\n"
                ④ AddHeader_ → "Connection: keep-alive\r\nContent-Type: text/html\r\n"
                ⑤ AddContent_
                    open → mmap → close
                    → "Content-Length: 1234\r\n\r\n"
                    → mmFile_ 指向文件内容
            → iov_[0] = writeBuff_, iov_[1] = mmFile_
        → return true
    → epoller_->ModFd(42, EPOLLOUT)   ← 改灯：准备上菜

T8: epoll_wait 返回，fd=42 灯亮 (EPOLLOUT)

T9: 主线程 DealWrite_(&users_[42])
    → threadpool_->AddTask(OnWrite_)

T10: 工作线程 OnWrite_(&users_[42])
     → HttpConn::write()
         → writev(42, iov_, 2)        ← 响应头 + 文件内容一次发出
         → ToWriteBytes() == 0
     → IsKeepAlive() == true → OnProcess（等下一个请求）
```

---

## 六、线程模型

```
┌───────────────────────────────────────────────────┐
│ 主线程（事件循环）:                                  │
│   while (true) {                                   │
│     epoll_wait()  ← 盯灯板                         │
│     timer_->tick() ← 处理超时                       │
│     DealListen_ / DealRead_ / DealWrite_            │
│     DealRead_/DealWrite_ → 丢进线程池               │
│   }                                                │
├───────────────────────────────────────────────────┤
│ 工作线程 ×8（线程池）:                               │
│   while (true) {                                   │
│     等任务 → 取任务 → unlock → 执行 → lock          │
│     OnRead_ → read + process                       │
│     OnWrite_ → writev                              │
│   }                                                │
├───────────────────────────────────────────────────┤
│ 日志线程 ×1（异步模式）:                              │
│   while (deque_->pop(msg)) {                       │
│     fputs(msg, fp_)  ← 写磁盘                      │
│   }                                                │
├───────────────────────────────────────────────────┤
│ EPOLLONESHOT 保证: 同一 fd 同时只有一个线程处理       │
│ 线程池 unlock 执行: 8 个线程可以同时处理不同连接       │
└───────────────────────────────────────────────────┘
```

---

## 七、性能优化清单

| 优化 | 技术 | 效果 |
|------|------|------|
| I/O 多路复用 | epoll (ET模式) | 单线程管理数千连接，O(1) 事件获取 |
| 连接并发 | 线程池 (8线程) | 8 个请求同时处理，避免线程频繁创建销毁 |
| 读取优化 | readv 分散读 | 一次系统调用读满 buffer + extrabuf |
| 写入优化 | writev 集中写 | 一次系统调用发出响应头 + 文件内容 |
| 文件发送 | mmap 零拷贝 | 文件不经过用户态缓冲区，省一次拷贝 |
| 任务传递 | std::move + forward | 避免 function 对象拷贝，引用计数不增加 |
| 查找优化 | unordered_map ref_ | fd → 定时器节点 O(1) |
| 超时管理 | 小根堆 | 只看堆顶，O(1) 判超时 |
| 数据库 | 连接池 + RAII | 预建连接，自动归还 |
| 日志 | 异步 BlockQueue | 业务线程不阻塞在磁盘 IO |
| 内存 | Buffer 先整理后扩容 | 减少不必要的内存重分配 |

---

## 八、编译与运行

### 环境要求

- Linux (WSL/虚拟机/原生)
- g++ 5.4+
- MySQL 5.7+ (libmysqlclient-dev)
- C++14

### 编译

```bash
cd TinyWebServer-master
g++ -std=c++14 -O2 -pthread \
    code/*.cpp \
    code/log/*.cpp \
    code/buffer/*.cpp \
    code/pool/*.cpp \
    code/timer/*.cpp \
    code/http/*.cpp \
    code/server/*.cpp \
    -lmysqlclient \
    -o webserver
```

### 运行

```bash
# 创建资源目录
mkdir -p resources
echo "<html><body>Hello World</body></html>" > resources/index.html

# 初始化数据库
mysql -u root -p < setup.sql

# 启动服务器
./webserver 8080 3 60000 1 0 1024 8 3306 root 123456 webserver 10
#           端口 模式 超时 日志 等级 队列 线程 DB端口 用户 密码 库名 池大小
```

### 参数说明

| 位置 | 参数 | 示例值 | 说明 |
|------|------|--------|------|
| 1 | port | 8080 | 监听端口 |
| 2 | trigMode | 3 | 0=LT+LT, 1=LT+ET, 2=ET+LT, 3=ET+ET |
| 3 | timeoutMS | 60000 | 连接超时（毫秒） |
| 4 | openLog | 1 | 0=关, 1=开 |
| 5 | logLevel | 0 | 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR |
| 6 | logQueSize | 1024 | 异步日志队列大小，0=同步 |
| 7 | threadNum | 8 | 线程池大小 |
| 8 | sqlPort | 3306 | MySQL 端口 |
| 9 | sqlUser | root | 数据库用户名 |
| 10 | sqlPwd | 123456 | 数据库密码 |
| 11 | dbName | webserver | 数据库名 |
| 12 | connPoolNum | 10 | 连接池大小 |

### 测试

```bash
# 浏览器访问
http://localhost:8080/index.html

# 命令行测试
curl -v http://localhost:8080/index.html

# 压力测试
webbench -c 1000 -t 30 http://localhost:8080/index.html
```

---

## 九、安全注意事项

| 问题 | 位置 | 严重程度 | 建议 |
|------|------|----------|------|
| SQL 注入 | `HttpRequest::UserVerify` | 高 | 使用 prepared statement |
| 明文密码 | 命令行传参 | 中 | 配置文件 + 环境变量 |
| 路径穿越 | `MakeResponse` stat | 中 | 校验 path 不含 `..` |
| 无请求体大小限制 | `HttpRequest::parse` | 低 | 加 Content-Length 上限检查 |
| MySQL 密码直接拼接 | `UserVerify` SQL 语句 | 高 | 参数化查询 |

---

## 十、模块依赖关系

```
main.cpp
  └── WebServer
        ├── Epoller
        ├── HeapTimer
        ├── ThreadPool
        ├── HttpConn
        │     ├── Buffer
        │     ├── HttpRequest ── SqlConnPool ── Log
        │     └── HttpResponse
        ├── SqlConnPool ── Log
        └── Log ── BlockQueue ── Buffer
```
