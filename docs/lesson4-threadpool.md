# 第4课：ThreadPool —— 线程池

---

## 一、为什么需要线程池

服务器要处理成千上万个请求，不可能来一个请求就新建一个线程——创建/销毁线程的开销很大。线程池的思路是**提前创建好固定数量的线程，有任务就分配，没任务就休眠**。

```
                            任务队列
                              │
    ┌─────────┬─────────┬─────┼─────┬─────────┬─────────┐
    ▼         ▼         ▼     ▼     ▼         ▼         ▼
 线程1     线程2     线程3   空闲  线程5     线程6     线程7
                              │
                        等任务来了 →
                        被唤醒干活
```

---

## 二、数据结构

```cpp
class ThreadPool {
private:
    struct Pool {
        std::mutex mtx_;                    // 互斥锁
        std::condition_variable cond_;      // 条件变量
        bool isClosed;                      // 关闭标志
        std::queue<std::function<void()>> tasks;  // 任务队列
    };
    std::shared_ptr<Pool> pool_;            // 用 shared_ptr 管理 Pool
};
```

**`std::function<void()>`** 是什么？

它是一个能装下任何"无参数、无返回值"的可调用对象（函数指针、lambda、bind 结果等）。线程池不关心任务具体是什么，只要能 `task()` 调用它就行。

**为什么用 `shared_ptr` 而不是 `unique_ptr`？**

构造函数里用 lambda 捕获了 `this`，多个线程共享同一个 `Pool`。`shared_ptr` 引用计数保证了最后一个线程退出时才释放。

```cpp
std::thread([this]() {    // 捕获 pool_ 的引用
    auto task = pool_->tasks.front();  // 多个线程共用 pool_
}).detach();
```

---

## 三、核心函数

### 3.1 构造函数 —— 启动 N 个线程

```cpp
explicit ThreadPool(int threadCount = 8) : pool_(std::make_shared<Pool>()) {
    for(int i = 0; i < threadCount; i++) {
        std::thread([this]() {
            std::unique_lock<std::mutex> locker(pool_->mtx_);
            while(true) {
                if(!pool_->tasks.empty()) {          // ① 有任务
                    auto task = std::move(pool_->tasks.front());
                    pool_->tasks.pop();
                    locker.unlock();                  // ② 提前解锁
                    task();                           // ③ 执行任务
                    locker.lock();                    // ④ 重新加锁
                } else if(pool_->isClosed) {          // ⑤ 关了
                    break;
                } else {
                    pool_->cond_.wait(locker);        // ⑥ 没任务，睡觉
                }
            }
        }).detach();   // ⑦ 分离线程，不 join
    }
}
```

**⑦ detach 是什么意思？**

`detach()` 后线程独立运行，主线程不用 `join` 等它。线程自己死活自己负责，析构时 `isClosed + notify_all` 通知它退出。

**③ 为什么执行任务前要 unlock？**

```cpp
locker.unlock();   // 先放锁
task();            // 执行任务（可能耗时很长，不放开锁别的线程全卡住）
locker.lock();     // 执行完再加回来
```

不提前解锁 → 一个线程做任务时其他所有线程等着拿锁，串行化了。

### 3.2 AddTask —— 投递任务

```cpp
template<typename T>
void AddTask(T&& task) {
    std::unique_lock<std::mutex> locker(pool_->mtx_);
    pool_->tasks.emplace(std::forward<T>(task));   // 放入队列
    pool_->cond_.notify_one();                     // 唤醒一个线程
}
```

**`T&&` 和 `std::forward`** —— 完美转发

不关心传进来的是左值还是右值，原样转发。调用者怎么传，线程池怎么接：

```cpp
threadpool.AddTask([](){ doSomething(); });          // 右值
auto f = std::bind(func, args);
threadpool.AddTask(f);                               // 左值（也能接）
```

**`emplace` vs `push`**：
- `push`：先构造临时对象，再拷贝进去
- `emplace`：直接在队列里原地构造，省一次拷贝

### 3.3 析构函数

```cpp
~ThreadPool() {
    if(pool_) {
        std::unique_lock<std::mutex> locker(pool_->mtx_);
        pool_->isClosed = true;      // 通知所有线程"该下班了"
    }
    pool_->cond_.notify_all();       // 唤醒所有休眠线程
}
```

每个线程被唤醒 → 检查 `isClosed` → `break` 退出 → detach 的线程自然结束。

---

## 四、知识点清单

### 知识点1：`std::function<void()>` —— 通用函数包装器

```cpp
std::function<void()> task;

task = [](){ cout << "lambda"; };              // 装 lambda
task = std::bind(myFunc, arg1, arg2);           // 装 bind 结果
task = normalFunc;                              // 装普通函数指针

task();  // 统一调用，不管里面装的是什么
```

### 知识点2：`std::make_shared` —— 更高效地创建 shared_ptr

```cpp
// 差：两次内存分配（一次给对象，一次给引用计数）
std::shared_ptr<Pool> p(new Pool);

// 好：一次内存分配（对象和引用计数放在一起）
auto p = std::make_shared<Pool>();
```

### 知识点3：`detach` vs `join`

| | detach | join |
|------|--------|------|
| 效果 | 线程独立运行 | 主线程等子线程结束 |
| 析构安全 | 通过标志位通知退出 | join 阻塞直到线程结束 |
| 本项目 | ✅ 用的这个 | Log 的 writeThread_ 用的这个 |

### 知识点4：`std::forward<T>` —— 完美转发

```cpp
template<typename T>
void AddTask(T&& task) {            // T&& = 万能引用，什么都能接
    pool_->tasks.emplace(std::forward<T>(task));  // 原样转发
}
```

左值进来就是左值，右值进来就是右值，不丢失信息。

### 知识点5：`std::bind` —— 绑定参数

```cpp
void foo(int a, int b) { ... }

auto f = std::bind(foo, 10, 20);     // 把 10,20 绑成 foo 的参数
f();                                  // 等价于 foo(10, 20)

auto g = std::bind(foo, 10, std::placeholders::_1);
g(99);                                // 等价于 foo(10, 99)
```

使用场景：把有参数的函数包装成 `void()`，扔进线程池。

---

## 五、和 BlockQueue 的关系

前面学的 BlockQueue 和 ThreadPool 设计思想完全一致：

| | BlockQueue | ThreadPool |
|------|------------|------------|
| 底层容器 | `deque<T>` | `queue<function<void()>>` |
| 同步机制 | mutex + 2个条件变量 | mutex + 1个条件变量 |
| 等待条件 | 满/空 | 空 |
| 唤醒方式 | notify_one | notify_one |

BlockQueue 是"一个队列 + 外部两个线程"，ThreadPool 是"一个队列 + N个线程都在函数里"。本质都是生产者-消费者模型。

---

## 六、需要掌握的程度

1. 线程池解决了什么问题？不用的代价是什么？
2. 构造函数里每个线程的 while 循环做了什么？三种分支是什么？
3. 为什么执行 task() 前要 unlock？
4. `detach` 和 `join` 的区别？为什么这里用 detach？
5. `std::function` 和 `std::bind` 各自是什么？
6. 析构时怎么让所有线程安全退出？
7. `T&&` 和 `std::forward` 的作用？

---

## 七、练习任务

1. 精读 `code/pool/threadpool.h`
2. ThreadPool 不需要写 .cpp（类似 BlockQueue，全在头文件里）
3. 手动画出构造函数里线程的 while 循环状态图
