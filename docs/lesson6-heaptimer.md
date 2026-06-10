# 第6课：HeapTimer —— 小根堆定时器

---

## 一、为什么需要定时器

HTTP 连接来了之后，有些客户端不发数据、也不关连接——死占着服务器资源。定时器给每个连接设一个"过期时间"，超时了自动关闭。

```
连接1: 最后活跃在 14:30:00 → 超时 60 秒 → 14:31:00 过期
连接2: 最后活跃在 14:30:45 → 超时 60 秒 → 14:31:45 过期
连接3: 最后活跃在 14:30:10 → 超时 60 秒 → 14:31:10 过期

定时器每 Tick 检查: 堆顶是谁？过期了吗？
  → 过期 → 触发回调关闭连接 → 弹出堆顶 → 看下一个
  → 没过期 → 等下一个 Tick
```

---

## 二、数据结构

```cpp
struct TimerNode {
    int id;                    // 连接的文件描述符
    TimeStamp expires;         // 超时时间点（绝对时间）
    TimeoutCallBack cb;        // 超时后执行的回调函数
    bool operator>(const TimerNode& t) { return expires > t.expires; }
};

class HeapTimer {
private:
    std::vector<TimerNode> heap_;              // 堆的底层数组
    std::unordered_map<int, size_t> ref_;      // id → 堆中的下标
};
```

### 小根堆

堆顶是**最早过期**的节点。检查超时时只看堆顶——堆顶过期了才处理，堆顶没过期后面的肯定都没过期（它们过期时间更晚）。

```
      [连接A: 14:31:00]         ← 堆顶（最早过期）
     /                \
[连接C: 14:32:30]  [连接B: 14:33:00]   ← 过期时间更晚
```

### `ref_` 映射表

堆是用数组存的，只知道下标不知道哪个 id 对应哪个下标。`ref_` 负责快速查找：

```cpp
ref_[42] = 3;    // fd=42 的连接在堆的第 3 个位置
```

---

## 三、核心函数

### 3.1 add —— 添加定时器

```cpp
void add(int id, int timeOut, const TimeoutCallBack& cb) {
    // ① 如果这个 id 已经存在 → 更新超时时间
    if(ref_.count(id)) {
        int tmp = ref_[id];
        heap_[tmp].expires = Clock::now() + MS(timeOut);
        heap_[tmp].cb = cb;
        // ② 调整堆（可能变小或变大）
        if(!siftdown_(tmp, heap_.size())) {
            siftup_(tmp);
        }
    } else {
        // ③ 新节点 → 插入末尾 → 上浮
        ref_[id] = heap_.size();
        heap_.push_back({id, Clock::now() + MS(timeOut), cb});
        siftup_(heap_.size() - 1);
    }
}
```

### 3.2 tick —— 处理超时节点

```cpp
void tick() {
    while(!heap_.empty()) {
        TimerNode node = heap_.front();
        // ① 堆顶没过期 → 后面的都没过期，不用看了
        if(std::chrono::duration_cast<MS>(node.expires - Clock::now()).count() > 0) {
            break;
        }
        // ② 过期了 → 触发回调关闭连接
        node.cb();
        pop();  // 弹出堆顶
    }
}
```

外部每隔一段时间调用一次 tick，比如在 epoll_wait 之前检查一下。

### 3.3 siftup_ —— 上浮（插入时用）

```cpp
void siftup_(size_t i) {
    while(i > 0) {
        size_t parent = (i - 1) / 2;     // 父节点下标
        if(heap_[parent] > heap_[i]) {   // 父 > 子（违反小根堆）
            SwapNode_(i, parent);
            i = parent;
        } else {
            break;
        }
    }
}
```

### 3.4 siftdown_ —— 下沉（删除后用）

```cpp
bool siftdown_(size_t i, size_t n) {
    bool moved = false;
    while(2 * i + 1 < n) {          // 有左孩子
        size_t smallest = i;
        if(heap_[2*i+1] < heap_[smallest]) smallest = 2*i+1;     // 左孩子更小
        if(2*i+2 < n && heap_[2*i+2] < heap_[smallest]) smallest = 2*i+2;  // 右孩子更小
        if(smallest == i) break;    // 已经是最小的了
        SwapNode_(i, smallest);
        i = smallest;
        moved = true;
    }
    return moved;
}
```

### 3.5 adjust —— 延长超时时间

```cpp
void adjust(int id, int newExpires) {
    size_t i = ref_[id];
    heap_[i].expires = Clock::now() + MS(newExpires);
    siftdown_(i, heap_.size());   // 时间变晚了 → 可能要下沉
}
```

活跃连接收到数据时调 `adjust`，延长它的超时时间——相当于"续命"。

---

## 四、知识点清单

### 知识点1：小根堆

数据结构课学过，这里复习：

```
用数组存二叉树:
  arr[i] 的父节点 = arr[(i-1)/2]
  arr[i] 的左孩子 = arr[2*i+1]
  arr[i] 的右孩子 = arr[2*i+2]

小根堆性质: arr[父] ≤ arr[任意孩子]
堆顶 arr[0] 永远是最小值
```

### 知识点2：`std::chrono` —— C++ 时间库

```cpp
#include <chrono>

typedef std::chrono::high_resolution_clock Clock;
typedef std::chrono::milliseconds MS;
typedef Clock::time_point TimeStamp;

auto now = Clock::now();                        // 当前时间点
auto expire = now + MS(60000);                  // 60 秒后过期
auto diff = duration_cast<MS>(expire - now);    // 时间差（毫秒）
```

### 知识点3：`std::function<void()>` —— 回调函数

```cpp
TimeoutCallBack cb = [fd](){ close(fd); };   // lambda 捕获 fd
timer.add(fd, 60000, cb);                     // 超时后自动 close(fd)
```

定时器不在乎回调是什么——可以是关连接、发警告、记录日志——只要它能像 `void()` 一样调用就行。

---

## 五、需要掌握的程度

1. 为什么用小根堆而不是普通遍历数组？
2. `ref_`（unordered_map）是什么作用？没有它怎么办？
3. `tick` 为什么检查堆顶没过期就 break？
4. `siftup_` 和 `siftdown_` 各自在什么场景用？
5. `adjust` 为什么可以延长超时？怎么实现的？

---

## 六、练习任务

1. 精读 `code/timer/heaptimer.h`
2. 实现 `heaptimer.cpp`（所有成员函数）
3. 编译通过
