# 第1课：Buffer —— 自动扩容的字符缓冲区

---

## 一、为什么需要 Buffer？

服务器接收 HTTP 请求时，数据从网络（socket）源源不断地到达，但有两个麻烦：

1. **不知道对方会发多少数据** —— 可能只有 10 字节的 GET 请求，也可能是带文件的 10MB POST 请求
2. **数据是分片到达的** —— 一次可能只收到半行，需要把多次收到的数据拼起来

如果你用固定数组：

```cpp
char buf[1024];   // 固定大小
// 问题1: 数据超过1024字节怎么办？溢出！
// 问题2: 读了500字节没用完，新数据来了只能往后写，写到末尾就满了
// 问题3: 已读完的数据占据空间，需要手动前移，又容易出错
```

Buffer 用一个**可自动扩容的 vector + 两个指针**优雅地解决了这些问题。

---

## 二、数据结构设计

```cpp
class Buffer {
private:
    std::vector<char> buffer_;         // 底层存储：动态数组，自动扩容
    std::atomic<std::size_t> readPos_; // 读指针：下一个待读取的字节位置
    std::atomic<std::size_t> writePos_;// 写指针：下一个可写入的字节位置
};
```

### 内存布局（核心！把这张图刻在脑子里）

```
buffer_:  [已处理掉的数据] [待读取的数据] [空闲空间       ]
           ← Prependable → ← Readable  → ← Writable     →
          ↑               ↑              ↑                ↑
     BeginPtr_()       readPos_      writePos_      buffer_.size()
```

### 三个基本公式

```cpp
PrependableBytes() = readPos_;                    // 前面已消费的空间
ReadableBytes()    = writePos_ - readPos_;        // 等着被处理的数据
WritableBytes()    = buffer_.size() - writePos_;  // 还能写的空间
```

> **类比**：想象一根水管，水从左往右流。左边是已经流走的水（Prependable），中间是正在流的水（Readable），右边是空管（Writable）。

---

## 三、核心函数详解

### 3.1 空间管理：`MakeSpace_` —— 整个类的灵魂

当你要写 500 字节，但 WritableBytes 只剩 200 时，`MakeSpace_` 登场。

```
场景：WritableBytes 不够用了

调用前:
  [aaaaaaaaa][bbbbbbbbbbbb][    空闲200   ]
   ↑ 已读     ↑ 未读150      ↑ writePos_
   readPos_
   总已读 = 9, Prependable = 9
   未读   = 12, Readable   = 12
   空闲   = 200, Writable  = 200
   总共需要500字节空闲，空闲只有200，不够！

策略A - 整理（优先）:
  把未读数据[bbbbbbbbbbbb] 挪到最前面
  → [bbbbbbbbbbbb][      空闲209        ]
  回收了之前已读的9字节空间，空闲变成 209
  如果209 >= 500? 还是不够，那就进入策略B

策略B - 扩容:
  buffer_.resize(writePos_ + 500 + 1);
  强制扩大 vector，保证至少有500字节可写

策略A 优先于策略B，因为：
  - 挪数据是内存操作，很快
  - resize 可能触发内存分配 + 数据拷贝，开销大
```

### 3.2 读取数据：`ReadFd` —— 分散读（Scatter I/O）

这是 Buffer 里最精妙的设计——用一个系统调用读满两个缓冲区。

```cpp
ssize_t Buffer::ReadFd(int fd, int* saveErrno) {
    char extrabuf[65536];              // ① 栈上临时空间，64KB
    struct iovec iov[2];

    iov[0].iov_base = BeginWrite();    // ② 第一块：buffer_ 剩余空间
    iov[0].iov_len  = WritableBytes();

    iov[1].iov_base = extrabuf;        // ③ 第二块：栈上临时空间
    iov[1].iov_len  = sizeof(extrabuf);

    const int iovcnt = (WritableBytes() < sizeof(extrabuf)) ? 2 : 1;
    // ④ 如果 buffer_ 剩余空间足够大，就不需要第二块

    ssize_t len = readv(fd, iov, iovcnt);
    // ⑤ 一次系统调用，内核自动填满两块区域

    if (len <= WritableBytes()) {
        writePos_ += len;               // ⑥ 全部落在 buffer_ 里
    } else {
        writePos_ = buffer_.size();     // buffer_ 写满
        Append(extrabuf, len - WritableBytes()); // ⑦ 溢出部分追加
    }
}
```

**为什么不用两次 `read`？**

```cpp
// 差的做法：两次系统调用
read(fd, buf1, len1);  // 系统调用1 → 用户态→内核态→用户态
read(fd, buf2, len2);  // 系统调用2 → 用户态→内核态→用户态

// 好的做法：一次系统调用
readv(fd, iov, 2);     // 一次系统调用，内核帮你分别填好
```

每次系统调用都有"用户态↔内核态"切换的开销。减少系统调用的次数，性能就上去了。

**为什么栈上临时空间是 65536 字节？**

这是 Linux 上 TCP 接收缓冲区的典型大小，足够装下单次 `readv` 能读到的最多数据。

### 3.3 写入数据：`WriteFd` / `Append`

```cpp
// 写入 socket（集中写）
ssize_t WriteFd(int fd, int* saveErrno) {
    ssize_t len = write(fd, Peek(), ReadableBytes());
    readPos_ += len;   // 写成功多少，读指针就前进多少
    return len;
}

// 追加数据到缓冲区（4个重载）
void Append(const std::string& str);   // string 版本
void Append(const char* str, size_t len);  // C字符串版本
void Append(const void* data, size_t len); // 通用版本
void Append(const Buffer& buff);           // 另一个Buffer版本
```

---

## 四、知识点清单

### 知识点1：`std::vector<char>` —— 动态数组

| 对比 | 原生数组 `char[]` | `std::vector<char>` |
|------|-------------------|---------------------|
| 大小 | 编译时固定 | 运行时可变 |
| 扩容 | 不支持 | `resize()` 自动扩容 |
| 边界 | 无检查，容易越界 | `at()` 有边界检查 |
| 拷贝 | 需要手动 memcpy | `=` 直接赋值 |
| 和C接口交互 | 天生的 | `&vec[0]` 或 `vec.data()` |

```cpp
std::vector<char> v(1024);     // 创建1024字节
v.resize(2048);                // 扩容到2048字节
char* ptr = &v[0];             // 拿到裸指针，可以传给C函数
```

### 知识点2：`std::atomic<size_t>` —— 原子变量

**为什么不用普通 `size_t`？**

```cpp
// 普通 int，多线程同时 ++ 会出事
int x = 0;
// 线程A: 读取x=0 → 加1 → 写回x=1
// 线程B: 读取x=0 → 加1 → 写回x=1  (B在A写回之前读了x)
// 结果: 两个线程都++了，但x只从0变成了1，丢失了一次更新！

// atomic<int>，硬件保证原子性
std::atomic<int> x(0);
// 线程A: x++  (不可打断)
// 线程B: x++  (不可打断)
// 结果: x一定变成2，不会有数据竞争
```

**原理**：CPU 提供 `LOCK` 前缀指令，保证读-改-写的过程不会被其他核打断。不需要加锁，性能很高。

> **注意**：`atomic` 只保证单个变量的操作是原子的，不保证多个操作的组合是原子的。比如 `if (readPos_ > 0) readPos_--;` 这个组合操作就不是原子的。

### 知识点3：`readv` / `writev` —— 分散读 / 集中写

```cpp
#include <sys/uio.h>

struct iovec {
    void  *iov_base;   // 内存起始地址
    size_t iov_len;    // 这块内存的大小
};

// readv: 从 fd 读数据，分散写入 iov 数组指定的多块内存
ssize_t readv(int fd, const struct iovec* iov, int iovcnt);

// writev: 把 iov 数组指定的多块内存的数据，集中写入 fd
ssize_t writev(int fd, const struct iovec* iov, int iovcnt);
```

**图解 readv**：

```
                   readv(fd, iov, 2)
                        │
    ┌───────────────────┼───────────────────┐
    ▼                                       ▼
iov[0]: buffer_剩余空间                 iov[1]: extrabuf[65536]
    │                                       │
    ▼                                       ▼
[数据数据数据...填满]                 [溢出数据...]
```

### 知识点4：初始化列表 vs 函数体内赋值

```cpp
// 初始化列表（推荐）
Buffer::Buffer(int initBuffSize)
    : buffer_(initBuffSize),   // 直接构造，一步到位
      readPos_(0),
      writePos_(0) {}

// 函数体内赋值（不推荐）
Buffer::Buffer(int initBuffSize) {
    buffer_ = std::vector<char>(initBuffSize);  // 先默认构造，再赋值 = 两步
    readPos_ = 0;
    writePos_ = 0;
}
```

对于 `vector`、`string` 这类有状态的类型，初始化列表直接调用构造函数，函数体内赋值则先默认构造再赋值，多一次操作。

### 知识点5：`ssize_t` vs `size_t`

```cpp
size_t  // 无符号整数，表示大小，最小值是0
ssize_t // 有符号整数，可以表示 -1（错误码）

// 典型用法:
ssize_t len = read(fd, buf, size);
if (len < 0) {
    // 出错了！如果用 size_t，-1 会变成一个巨大的正数，永远进不来这里
}
```

### 知识点6：`&*buffer_.begin()` —— 为什么这样写？

```cpp
char* BeginPtr_() {
    return &*buffer_.begin();  
    // begin() 返回 iterator
    // *iterator 返回 iterator 指向的元素的引用
    // &引用 得到该元素的地址 = 裸指针
}

// 可以直接用:
return buffer_.data();  // C++11 引入，语义更清晰
```

两种写法等价，`data()` 更现代，但原作者用的是迭代器写法。

---

## 五、函数调用关系图

```
外部调用
    │
    ├── ReadFd(fd) ───── 读网络数据到缓冲区
    │       └── readv() ─── 系统调用
    │       └── Append() ─── 溢出数据追加
    │
    ├── WriteFd(fd) ──── 缓冲区数据写到网络
    │       └── write() ─── 系统调用
    │
    ├── Append() ─────── 手动追加数据
    │       └── EnsureWriteable()
    │       │       └── MakeSpace_()
    │       │               ├── resize() (扩容)
    │       │               └── std::copy() (整理)
    │       └── std::copy() + HasWritten()
    │
    ├── Peek() ───────── 查看可读数据（不消费）
    ├── Retrieve() ───── 消费 len 字节（移动读指针）
    ├── RetrieveAll() ── 清空缓冲区
    └── RetrieveAllToStr() ── 取出数据为string并清空
```

---

## 六、需要掌握的程度

学完本课，你应该能回答这些问题：

1. Buffer 用哪两个指针管理内存？各自是什么类型？为什么用这个类型？
2. `PrependableBytes`、`ReadableBytes`、`WritableBytes` 分别怎么计算？
3. `MakeSpace_` 的"先整理、后扩容"策略，每一步做了什么？
4. `ReadFd` 为什么用 `readv` 而不是 `read`？
5. 栈上临时空间 `extrabuf` 是多大？为什么是这个大小？
6. `atomic` 和普通 `int` 有什么区别？什么场景必须用 `atomic`？
7. 初始化列表和函数体内赋值的区别是什么？

---

## 七、你的练习任务

1. 精读 `buffer.cpp`，确认每个函数都理解
2. **删掉 `buffer.cpp`**，只看着 `buffer.h` 自己重新实现
3. 用以下命令编译不报错：

```bash
cd /mnt/d/product/webserver/TinyWebServer-master
g++ -std=c++14 -c code/buffer/buffer.cpp -o /tmp/buffer.o
```

4. 过关后，进入第2课 BlockQueue
