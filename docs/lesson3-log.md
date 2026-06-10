# 第3课：Log —— 异步日志系统

---

## 一、Log 在整个项目中的位置

```
服务器运行中...

工作线程1: 处理HTTP请求 → 出错 → 记日志
工作线程2: 处理HTTP请求 → 成功 → 记日志
工作线程3: 处理HTTP请求 → 警告 → 记日志
    │              │              │
    └──────────────┼──────────────┘
                   ▼
          BlockQueue<string>     ← 日志消息排队
                   │
                   ▼
           专门的写日志线程       ← 从队列取消息，写入磁盘
                   │
                   ▼
            磁盘上的 .log 文件
```

工作线程不直接写磁盘（慢），而是把日志消息**丢进阻塞队列就完事**。后台线程专职写盘。这就是"异步日志"。

---

## 二、三个设计要点

### 2.1 单例模式 —— 全局只有一个 Log 对象

```cpp
// log.cpp 第33-36行
Log* Log::Instance() {
    static Log log;       // 局部静态变量
    return &log;          // 整个程序生命周期内只构造一次
}
```

为什么只要一个？

- 写日志只需要**一个文件**、**一个写线程**、**一个队列**。多个 Log 对象反而互相抢文件，而且浪费资源。

C++11 保证：`static` 局部变量的初始化是**线程安全**的——100 个线程同时调 `Instance()`，`Log` 只构造一次。

### 2.2 同步 vs 异步 —— init 里的选择

```cpp
// log.cpp 第55-73行
void Log::init(int level, const char* path, const char* suffix, int maxQueCapacity) {
    if(maxQueCapacity) {           // 传了队列容量 → 异步模式
        isAsync_ = true;
        deque_ = make_unique<BlockQueue<string>>(maxQueCapacity);  // 创建阻塞队列
        writeThread_ = make_unique<thread>(FlushLogThread);        // 启动写线程
    } else {                       // 没传 → 同步模式（调试用）
        isAsync_ = false;
    }
}
```

```
maxQueCapacity > 0  →  异步: write() 把消息丢进队列，后台线程写盘
maxQueCapacity = 0  →  同步: write() 自己直接 fputs 写盘
```

### 2.3 可变参数 —— 像 printf 一样用

```cpp
// log.h 第63-70行 —— 宏定义
#define LOG_BASE(level, format, ...) \
    do {\
        Log* log = Log::Instance();\
        if (log->IsOpen() && log->GetLevel() <= level) {\
            log->write(level, format, ##__VA_ARGS__); \
            log->flush();\
        }\
    } while(0);

#define LOG_DEBUG(format, ...) do {LOG_BASE(0, format, ##__VA_ARGS__)} while(0);
#define LOG_INFO(format, ...)  do {LOG_BASE(1, format, ##__VA_ARGS__)} while(0);
#define LOG_WARN(format, ...)  do {LOG_BASE(2, format, ##__VA_ARGS__)} while(0);
#define LOG_ERROR(format, ...) do {LOG_BASE(3, format, ##__VA_ARGS__)} while(0);
```

使用者只需：

```cpp
LOG_INFO("客户端 %s 连接成功，端口 %d", ip, port);
// 等价于: Log::Instance()->write(1, "客户端 %s 连接成功，端口 %d", ip, port);
```

---

## 三、核心函数详解

### 3.1 `write` —— 构造一条日志（最核心）

```cpp
// log.cpp 第103-163行
void Log::write(int level, const char *format, ...) {
```

分两大步：**管理日志文件** + **写内容**。

#### 第一步：管理日志文件

```cpp
struct timeval now = {0, 0};
gettimeofday(&now, nullptr);        // 获取当前时间（精确到微秒）
struct tm *sysTime = localtime(&tSec);

// 需要新建日志文件吗？两种情况：
// ① 过了一天 (toDay_ != 今天) → 新文件
// ② 一个文件超过50000行了 → 新文件（-1, -2...后缀区分）
if (toDay_ != t.tm_mday || (lineCount_ && (lineCount_ % MAX_LINES == 0))) {
    // 构造新文件名，关闭旧文件，打开新文件
    // 文件名示例: ./log/2026_06_02.log
    // 超行数:    ./log/2026_06_02-1.log
}
```

```
./log/
  ├── 2026_06_01.log      ← 昨天的
  ├── 2026_06_02.log      ← 今天的，第一个文件
  ├── 2026_06_02-1.log    ← 今天超过50000行，第二个
  └── 2026_06_02-2.log    ← 又超过50000行，第三个
```

#### 第二步：拼内容

```cpp
// ① 时间戳
snprintf(buff_.BeginWrite(), 128, "%d-%02d-%02d %02d:%02d:%02d.%06ld ",
         t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
         t.tm_hour, t.tm_min, t.tm_sec, now.tv_usec);
buff_.HasWritten(n);

// ② 日志等级
AppendLogLevelTitle_(level);  // [debug] / [info] / [warn] / [error]

// ③ 用户的消息（可变参数）
va_start(vaList, format);
vsnprintf(buff_.BeginWrite(), buff_.WritableBytes(), format, vaList);
va_end(vaList);
buff_.HasWritten(m);

// ④ 换行
buff_.Append("\n\0", 2);
```

最终拼出一条日志：

```
2026-06-02 14:32:05.123456 [error] 文件 logo.png 不存在
←时间戳→               ←等级→  ←用户消息→
```

#### 第三步：输出

```cpp
if(isAsync_ && deque_ && !deque_->full()) {
    deque_->push_back(buff_.RetrieveAllToStr());  // 异步：丢进队列
} else {
    fputs(buff_.Peek(), fp_);                     // 同步：直接写文件
}
buff_.RetrieveAll();  // 清空 buff_，准备下一条
```

这里的 `buff_` 是 Log 自己的 Buffer（不是阻塞队列），用来拼日志字符串。拼好后要么丢进阻塞队列（异步），要么直接写文件（同步）。

### 3.2 `AsyncWrite_` —— 后台写线程

```cpp
// log.cpp 第46-52行
void Log::AsyncWrite_() {
    string str = "";
    while(deque_->pop(str)) {      // 阻塞等待，有消息就取出来
        lock_guard<mutex> locker(mtx_);
        fputs(str.c_str(), fp_);   // 写入文件
    }
}
```

这个函数跑在单独的线程里，无限循环从阻塞队列取消息写盘。**只有 `Close()` 被调用时才会退出循环。**

### 3.3 `FlushLogThread` —— 启动写线程的入口

```cpp
// log.cpp 第41-42行
void Log::FlushLogThread() {
    Log::Instance()->AsyncWrite_();
}
```

因为 `AsyncWrite_` 是私有函数，不能直接传给 `std::thread`。用这个静态函数做中转：拿到单例 → 调私有函数。

### 3.4 为什么 `LOG_BASE` 用 `do { ... } while(0)` 包起来

```cpp
#define LOG_BASE(level, format, ...) \
    do { ... } while(0);
```

这是宏定义的经典技巧。不用 `do-while` 会出问题：

```cpp
// 不加 do-while(0) 的宏：
#define LOG(msg) log.write(msg); log.flush();

// 如果用在 if 后面：
if (error)
    LOG("出错");   // 展开成: log.write("出错"); log.flush();
// 看起来没问题

// 但这样写就出事了：
if (error)
    LOG("出错");
else
    return;
// 展开后:
// if (error)
//     log.write("出错");
// log.flush();         ← flush 不在 if 里面了！
// else                 ← else 找不到配对的 if，编译错误！
```

用 `do { ... } while(0)` 包起来：展开后是一个完整的语句块，不管怎么用都不会断。

---

## 四、知识点清单

### 知识点1：单例模式（Singleton）

保证一个类**全局只有一个实例**，并提供全局访问点。

```cpp
// 懒汉模式 —— C++11 最简写法
Log* Log::Instance() {
    static Log log;    // 第一次调用时才构造
    return &log;
}
```

| 写法 | 线程安全 | 复杂度 |
|------|----------|--------|
| 局部静态变量（这个项目） | ✅ C++11 保证 | 最简单 |
| 双重检查锁 + new | ✅ | 复杂，容易写错 |
| 饿汉模式（全局变量） | ✅ | 浪费（不用也构造） |

### 知识点2：`va_list` —— 可变参数

```cpp
#include <stdarg.h>

void write(int level, const char *format, ...) {  // ... 表示参数数量可变
    va_list vaList;                        // ① 声明参数列表
    va_start(vaList, format);              // ② 从 format 后面开始读取可变参数
    vsnprintf(buf, size, format, vaList);  // ③ 格式化到字符串
    va_end(vaList);                        // ④ 清理
}

// 调用
write(1, "用户 %s，年龄 %d", "张三", 25);
//           format 指向这里 ↑
// va_start 从 format 后面的参数开始逐个读取: "张三"、25
```

`...` 是 C 语言的语法，`va_list` 就是用来读取这些不确定数量的参数的。

### 知识点3：`snprintf` vs `vsnprintf`

```cpp
// snprintf: 直接传可变参数
snprintf(buf, size, "用户 %s，年龄 %d", "张三", 25);

// vsnprintf: 传 va_list（间接传可变参数）
vsnprintf(buf, size, format, vaList);
```

因为 `write` 自己就是可变参数函数，它不能再把 `...` 直接传给 `snprintf`（C 语言限制），必须用 `va_list` 中转。

### 知识点4：`do { ... } while(0)` 宏技巧

```cpp
// 正确：展开后是一个完整的语句块
#define MACRO do { stmt1; stmt2; } while(0);

// 用在 if-else 不会有问题：
if (cond)
    MACRO;       // → if (cond) do { stmt1; stmt2; } while(0);
else             //   分号来自 while(0); ← 一个完整的语句
    other();
```

`while(0)` 保证只执行一次，`do-while` 保证展开后是一个不可分割的语句块。

### 知识点5：`fputs` vs `fprintf`

```cpp
fputs(str, fp);           // 写字符串（无格式化），快
fprintf(fp, "%s", str);   // 写格式化字符串，慢（需要解析格式串）
```

写日志已经是拼好的字符串了，不需要再格式化，所以用 `fputs`（更快）。

### 知识点6：`fflush`

```cpp
fflush(fp_);  // 强制把缓冲区数据真正写入磁盘
```

`fputs` 只是写到 C 库的缓冲区里，**数据可能还在内存中**。`fflush` 强制刷到磁盘。服务器崩溃时，没 flush 的日志就丢了。

---

## 五、一条日志的完整旅程（异步模式）

```
工作线程调用 LOG_ERROR("文件 %s 不存在", filename);
    │
    ▼
LOG_ERROR 宏展开 → LOG_BASE(3, "文件 %s 不存在", filename)
    │
    ▼
Log::Instance()->write(3, "文件 %s 不存在", filename)
    │
    ├── ① 检查日期/行数，决定是否创建新日志文件
    │
    ├── ② 在 buff_ 里用 snprintf 拼出:
    │      "2026-06-02 14:32:05.123456 [error] 文件 logo.png 不存在\n"
    │
    ├── ③ buff_.RetrieveAllToStr() 取出字符串
    │
    ├── ④ deque_->push_back(str)  丢进阻塞队列
    │
    └── ⑤ log->flush()  唤醒后台写线程
            │
            ▼
    后台线程 AsyncWrite_():
    while(deque_->pop(str)) {
        fputs(str.c_str(), fp_);   ← 真正写磁盘
    }
```

---

## 六、函数调用关系图

```
LOG_INFO(fmt, ...) / LOG_WARN / LOG_ERROR / LOG_DEBUG
    │
    └── LOG_BASE(level, fmt, ...)
            │
            └── Log::Instance()->write(level, fmt, ...)
                    │
                    ├── gettimeofday() ── 获取时间
                    ├── localtime() ──── 转为年月日时分秒
                    ├── snprintf ─────── 拼接时间戳
                    ├── AppendLogLevelTitle_() ── 拼接 [info]/[error]
                    ├── vsnprintf ────── 拼接用户消息
                    │
                    ├── (异步) deque_->push_back() ── 丢进阻塞队列
                    │       └── AsyncWrite_() ── 后台线程写盘
                    │           └── fputs()
                    │
                    └── (同步) fputs(fp_) ── 直接写盘
```

---

## 七、需要掌握的程度

1. 单例模式是什么？Log 是怎么实现单例的？为什么线程安全？
2. 同步日志和异步日志的区别？各有什么优缺点？
3. `...` 和 `va_list` 怎么配合？为什么需要 `va_list`？
4. `do { ... } while(0)` 在宏里起什么作用？
5. 日志文件什么时候会"切换"（新文件）？
6. `buff_`（Log 的成员）和阻塞队列里的 string 是什么关系？
7. 析构函数里为什么是 `join` 而不是 `detach`？

---

## 八、你的练习任务

1. 精读 `code/log/log.h` 和 `code/log/log.cpp`
2. 画出异步模式下 `write()` 函数的完整流程图
3. 在纸上写出 `LOG_ERROR("第%d次尝试失败", 3)` 这一句展开后的完整代码
4. 过关后，进入第4课 ThreadPool
