# 第2课：BlockQueue —— 线程安全的阻塞队列

---

## 一、为什么需要 BlockQueue？

假设两个线程要配合干活：

```
工作线程：处理完一个 HTTP 请求，需要记录一条日志
日志线程：专门负责把日志写入磁盘
```

如果直接用普通的 `std::deque`：

```cpp
std::deque<std::string> q;

// 工作线程
q.push_back("一条日志");    // 写

// 日志线程
q.pop_front();              // 读

// 同时读写 → 数据竞争 → 程序崩溃！
```

更麻烦的是**速度不匹配**——工作线程一秒能产生几百条日志，日志线程写磁盘很慢。队列满了怎么办？队列空了怎么办？

BlockQueue 解决了这三个问题：

| 问题 | BlockQueue 的解法 |
|------|-------------------|
| 数据竞争（同时读写） | 互斥锁 `mutex`，每次只能一个线程操作队列 |
| 队列满了，生产者太快 | 条件变量让生产者**睡着等待**，有空位再唤醒 |
| 队列空了，消费者没活干 | 条件变量让消费者**睡着等待**，有数据再唤醒 |

---

## 二、数据结构设计

```cpp
template<typename T>       // 模板：可以存任意类型
class BlockQueue {
private:
    std::deque<T> deq_;                    // ① 底层：双端队列
    std::mutex mtx_;                       // ② 互斥锁
    bool isClose_;                         // ③ 关闭标志
    size_t capacity_;                      // ④ 最大容量
    std::condition_variable condConsumer_; // ⑤ 消费者条件变量
    std::condition_variable condProducer_; // ⑥ 生产者条件变量
};
```

### 成员逐个解析

**① `std::deque<T>` —— 双端队列**

`deque`（读音 deck）是 C++ 标准库的"双端队列"，头和尾都能高效插入删除：

```cpp
deq_.push_back(item);   // 尾插
deq_.push_front(item);  // 头插
deq_.pop_front();       // 头删
deq_.pop_back();        // 尾删
```

对比 `vector`：`vector` 头插很慢（要移动所有元素），`deque` 头尾都 O(1)。

**② `std::mutex` —— 互斥锁**

保证同一时刻只有一个线程操作队列：

```
线程A 加锁成功 → 操作队列 → 解锁
线程B 尝试加锁  → 阻塞等待 → 加锁成功 → 操作队列 → 解锁
```

**③ `isClose_` —— 关闭标志**

析构时设为 true，通知所有等待中的线程"该结束了"。

**④ `capacity_` —— 最大容量**

队列最多存多少个元素。满了生产者就阻塞。

**⑤⑥ 两个条件变量 —— 整个类的灵魂**

```
condConsumer_  → 消费者睡/醒
condProducer_  → 生产者睡/醒
```

它们让线程能够**等待特定条件成立**，而不是空转死循环浪费 CPU。

---

## 三、核心函数详解

### 3.1 `push_back` —— 生产者放数据

```cpp
void BlockQueue<T>::push_back(const T& item) {
    std::unique_lock<std::mutex> locker(mtx_);     // ① 加锁
    while(deq_.size() >= capacity_) {              // ② 队列满了？
        condProducer_.wait(locker);                 // ③ 睡着等
    }
    deq_.push_back(item);                          // ④ 放进队列
    condConsumer_.notify_one();                    // ⑤ 唤醒一个消费者
}                                                   // ⑥ } 时自动解锁
```

逐行解释：

```
① unique_lock 加锁，拿到队列的独占访问权
② 检查条件：队列满了吗？
③ 满了 → 调用 wait()：
     - 自动解锁（让消费者能进来取东西）
     - 线程进入睡眠状态（不占 CPU）
     - 被唤醒后自动重新加锁
④ 有空位了 → 把数据放进队列
⑤ 通知消费者："有货了，起来拿吧"
⑥ 离开作用域，locker 析构 → 自动解锁
```

**为什么用 `while` 而不是 `if`？**

```cpp
// 错误写法
if(deq_.size() >= capacity_) {  // 只检查一次
    condProducer_.wait(locker);  // 醒来后直接往下走，可能队列还是满的
}

// 正确写法
while(deq_.size() >= capacity_) {  // 醒来后再次检查
    condProducer_.wait(locker);     // 如果还是满的，继续睡
}
```

线程可能**被意外唤醒**（虚假唤醒），也可能醒来后队列被别的线程抢先填满了。用 `while` 保证醒来后条件不满足就继续等。

### 3.2 `pop` —— 消费者取数据

```cpp
bool BlockQueue<T>::pop(T& item) {
    std::unique_lock<std::mutex> locker(mtx_);     // ① 加锁
    while(deq_.empty()) {                          // ② 队列空了？
        condConsumer_.wait(locker);                 // ③ 睡着等
    }
    item = deq_.front();                            // ④ 取出第一个元素
    deq_.pop_front();
    condProducer_.notify_one();                     // ⑤ 唤醒一个生产者
    return true;                                    // ⑥
}
```

逻辑和 push_back 对称，只是方向反过来：

```
push_back: 满 → 生产：等     空 → 放进去     → 唤醒消费：
pop:       空 → 消费：等     有 → 取出来     → 唤醒生产：
```

### 3.3 `pop` 带超时版本

```cpp
bool BlockQueue<T>::pop(T& item, int timeout) {
    std::unique_lock<std::mutex> locker(mtx_);
    while(deq_.empty()) {
        if(condConsumer_.wait_for(locker, std::chrono::seconds(timeout))
                == std::cv_status::timeout) {
            return false;   // 超时了还没数据，返回 false
        }
        if(isClose_) {
            return false;   // 队列关闭了，返回 false
        }
    }
    item = deq_.front();
    deq_.pop_front();
    condProducer_.notify_one();
    return true;
}
```

和普通 `pop` 的区别：不会无限等。等够了 `timeout` 秒还没数据就放弃，返回 `false`。定时器模块用这个来检测超时连接。

### 3.4 `Close` —— 优雅关闭

```cpp
void BlockQueue<T>::Close() {
    clear();                              // 清空队列
    isClose_ = true;                      // 设关闭标志
    condConsumer_.notify_all();           // 唤醒所有等待的消费者
    condProducer_.notify_all();           // 唤醒所有等待的生产者
}
```

析构函数里调用 Close，保证程序结束时所有阻塞的线程都被唤醒，不会卡死。

### 3.5 `flush` —— 唤醒消费者

```cpp
void BlockQueue<T>::flush() {
    condConsumer_.notify_one();    // 唤醒一个等待的消费者
}
```

不操作数据，只是发信号："别等了，起来干活"。

---

## 四、知识点清单

### 知识点1：`std::mutex` —— 互斥锁

```cpp
#include <mutex>

std::mutex mtx_;

// 抢到锁的线程继续执行，没抢到的阻塞等待
mtx_.lock();
// ... 关键代码，同一时刻只有一个线程在这儿 ...
mtx_.unlock();
```

**类比**：公共厕所的门锁。进去的人锁门，外面的人排队等。出来的人开锁，下一个进去。

### 知识点2：`std::lock_guard` —— 自动锁

```cpp
{
    std::lock_guard<std::mutex> locker(mtx_);  // 构造时 lock
    // ... 操作 ...
}                                                // 析构时自动 unlock
```

| 对比 | 手动 lock/unlock | lock_guard |
|------|-----------------|------------|
| 忘记解锁 | 可能，死锁风险 | 不可能，自动析构 |
| 抛异常 | 可能跳过 unlock | 析构一定执行 |
| 代码量 | 多 | 少 |

**永远不会因为忘了 unlock 或者抛异常导致死锁。**

### 知识点3：`std::unique_lock` —— 灵活锁

比 `lock_guard` 多两个能力：

```cpp
std::unique_lock<std::mutex> locker(mtx_);

locker.unlock();   // 手动提前解锁，lock_guard 做不到
locker.lock();     // 手动重新上锁，lock_guard 做不到
```

**条件变量要求 unique_lock**，因为 wait 的时候要自动 unlock，被唤醒后要自动 lock。只有 `unique_lock` 支持这种操作。

### 知识点4：`std::condition_variable` —— 条件变量

```cpp
// 等待方
std::unique_lock<std::mutex> locker(mtx_);
condVar.wait(locker);              // 解锁 + 休眠
// 被唤醒 → 自动重新加锁，继续执行

// 通知方
condVar.notify_one();              // 唤醒一个等待的线程
condVar.notify_all();              // 唤醒所有等待的线程
```

**wait 内部做了什么？**

```
wait(locker):
  ① locker.unlock()          // 先解锁，让别的线程能进来
  ② 线程挂起，进入休眠       // 不消耗 CPU
  ③ 被唤醒后 locker.lock()   // 重新加锁
  ④ wait 返回，继续执行
```

三步是原子执行的——从调 wait 到线程挂起之间不会有数据被修改，这是操作系统保证的。

### 知识点5：`std::deque` —— 双端队列

```cpp
#include <deque>

std::deque<int> d;

d.push_back(1);     // 尾插  [1]
d.push_back(2);     // 尾插  [1, 2]
d.push_front(3);    // 头插  [3, 1, 2]
d.pop_front();      // 头删  [1, 2]
d.pop_back();       // 尾删  [1]

d.front();          // 访问队首  1
d.back();           // 访问队尾  1
```

### 知识点6：`template<typename T>` —— 类模板

```cpp
// 定义时，T 是占位符
template<typename T>
class BlockQueue {
    std::deque<T> deq_;
    void push_back(const T& item);
};

// 使用时，T 替换成实际类型
BlockQueue<std::string> logQueue;   // T → string
BlockQueue<int>         intQueue;   // T → int
```

**为什么要用模板？** 同样的队列逻辑，能存 string、能存 int、能存任何类型。不写模板你得为每种类型写一套代码。

### 知识点7：虚假唤醒

线程可能在 `wait` 中被**没有任何通知的情况下意外唤醒**（操作系统调度导致）。这不是 bug，是 c++ 标准允许的行为。所以必须用 `while` 而不是 `if` 来检查条件：

```cpp
// 错误
if(deq_.empty()) cond.wait(locker);  // 虚假唤醒后不检查，空队列也取数据 → 崩溃

// 正确
while(deq_.empty()) cond.wait(locker);  // 虚假唤醒后重新检查，还空就接着等
```

---

## 五、生产者-消费者模型（核心架构图）

```
   ┌──────────────┐                    ┌──────────────┐
   │ 生产者线程1   │                    │ 消费者线程1   │
   │ 生产者线程2   │                    │ 消费者线程2   │
   │ ...          │                    │ ...          │
   └──┬──┬──┬─────┘                    └──┬──┬──┬─────┘
      │  │  │                            │  │  │
      ▼  ▼  ▼  push_back               ▲  ▲  ▲  pop
   ┌────────────────────────────────────────────┐
   │            BlockQueue<T>                   │
   │  ┌─────────────────────────────────────┐   │
   │  │  [item1][item2][item3]...[itemN]    │   │
   │  │  ← deque<T> 底层存储                │   │
   │  └─────────────────────────────────────┘   │
   │                                            │
   │  满 → 生产者 wait(condProducer_)           │
   │  空 → 消费者 wait(condConsumer_)           │
   │  有数据 → notify(condConsumer_)            │
   │  有空位 → notify(condProducer_)            │
   └────────────────────────────────────────────┘
```

---

## 六、函数调用关系图

```
外部调用
    │
    ├── push_back(item) ── 生产者放数据
    │       ├── unique_lock 加锁
    │       ├── while(满) → wait(condProducer_)  生产者休眠
    │       ├── deque::push_back(item)
    │       └── notify(condConsumer_)            唤醒消费者
    │
    ├── pop(item) ────── 消费者取数据
    │       ├── unique_lock 加锁
    │       ├── while(空) → wait(condConsumer_)  消费者休眠
    │       ├── item = deque::front()
    │       ├── deque::pop_front()
    │       └── notify(condProducer_)            唤醒生产者
    │
    ├── pop(item, timeout) ── 带超时的取数据
    │       ├── while(空)
    │       │     ├── wait_for(timeout) → 超时返回 false
    │       │     └── isClose_ → 关闭返回 false
    │       └── 取数据 + 唤醒生产者
    │
    ├── flush() ──────── 唤醒一个消费者
    │
    └── Close() ──────── 关闭队列
            ├── clear() 清空
            ├── isClose_ = true
            └── notify_all 唤醒所有线程
```

---

## 七、需要掌握的程度

1. 为什么需要 BlockQueue？不用它会有什么问题？
2. `mutex` 是什么？`lock_guard` 和 `unique_lock` 有什么区别？什么场景用哪个？
3. 条件变量 `wait` 的时候发生了什么？为什么用 `while` 而不是 `if`？
4. `push_back` 和 `pop` 的完整流程，每一步做什么？
5. 为什么要两个条件变量（condConsumer 和 condProducer）而不是一个？
6. 什么是虚假唤醒？
7. `template<typename T>` 是什么意思？为什么 BlockQueue 用模板？
8. `deque` 和 `vector` 有什么区别？

---

## 八、你的练习任务

1. 精读 `code/log/blockqueue.h`，确认每个函数都理解
2. 回答：push_back 里 wait 的时候锁去哪了？被唤醒后锁又回来了吗？
3. 回答：为什么 Close 里要先 clear 再设 isClose_？
4. 过关后，进入第3课 Log

> **注意**：BlockQueue 是模板类，实现在头文件里全部写好了，不需要写 `.cpp`。你只需要**读懂它**。
