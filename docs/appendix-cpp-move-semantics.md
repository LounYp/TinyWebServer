# 附录：C++ 左值、右值与移动语义

---

## 一、问题的起点

```cpp
vector<int> makeNumbers() {
    vector<int> v;
    v.push_back(1);
    v.push_back(2);
    return v;
}

vector<int> nums = makeNumbers();
```

`v` 是局部变量，里面有 100 万个 int（4MB 数据）。`return v` 之后 `v` 就要被销毁了，但如果编译器**拷贝**它——分配 4MB 新内存、把 100 万个 int 逐个复制到新内存、再销毁旧内存——这个开销是完全没有必要的。

正确的做法：**直接把 v 内部的那根指针交给 nums，v 变成空壳，然后销毁空壳。** 零分配、零拷贝。

C++ 的移动语义就是给这个问题设计的。

---

## 二、五类值

| 类别 | 中文 | 判断标准 | 例子 |
|------|------|----------|------|
| **lvalue** | 左值 | 有名字、能取地址、作用域持续 | `int a`, `string s` |
| **prvalue** | 纯右值 | 字面量、临时结果、没有名字 | `42`, `"hello"`, `a+b` |
| **xvalue** | 将亡值 | 被 `std::move` 标记为马上销毁 | `std::move(a)` |
| **glvalue** | 广义左值 | lvalue + xvalue | |
| **rvalue** | 右值 | prvalue + xvalue | |

日常编程只需要记住两个：

```
左值: 有名字，不能偷
  int a = 10;        // a 是左值
  string s = "hi";   // s 是左值

右值: 没名字，可以偷
  42, "hi", a+b      // 纯右值
  std::move(a)       // 将亡值（被我手动标记为"可以偷"）
```

---

## 三、一条铁律

**有名字的就是左值，没名字的就是右值，跟类型无关。**

```cpp
string&& rr = std::move(someStr);
// rr 的类型是 string&&（右值引用）
// 但 rr 是左值！它有名字，能取 &rr

void bar(string&& s) {
    // s 的类型是右值引用
    // 但 s 是左值！有名字
    string x = s;              // 拷贝！s 是左值
    string y = std::move(s);   // 移动！必须 move
}
```

"右值引用类型"和"是右值"是两码事。类型写在声明里，值类别看有没有名字。

---

## 四、左值引用 —— 绑左值，标记"不能偷"

```cpp
int a = 10;
int& ref = a;        // T& = 左值引用，只能绑左值
ref = 20;            // 操作 ref 就是操作 a

void foo(string& s);  // 接收左值引用
foo(a);               // ✅
foo("hi");            // ❌ "hi" 是右值，不能绑

// 例外: const 左值引用可以绑右值（延寿）
const string& cr = "hello";  // ✅ "hello" 的生命被延长到 cr 的生存期
```

**语义**：这个东西有主人，后面还要用，别偷。

---

## 五、右值引用 —— 绑右值，标记"可以偷"

```cpp
void foo(string&& s);  // 接收右值引用

foo("hello");          // ✅ 字面量，可以偷
foo(a + b);            // ✅ 临时结果，可以偷
foo(std::move(a));     // ✅ 手动标记，可以偷
foo(a);                // ❌ a 是左值，不能绑到右值引用

// 移动构造函数就是靠这个来重载的：
class string {
    string(const string& s);   // 拷贝构造：接收左值引用 → 不能偷 → 深拷贝
    string(string&& s);        // 移动构造：接收右值引用 → 可以偷 → 指针转移
};
```

**语义**：这个东西没有人要了，把它的内部资源直接拿走。

---

## 六、万能引用 —— 不预设身份

```cpp
template<typename T>
void foo(T&& arg);  // T&& 在模板中正在被推导 → 万能引用

// 不是万能引用的情况:
void foo(int&& x);           // int 不是模板参数 → 纯右值引用
vector<int>::push_back(T&&); // T 在类实例化时已确定 → 纯右值引用
```

万能引用的规则：

```
调 foo(左值) → T 推导为 Type& → 参数展开为 Type& && → 折叠为 Type&（左值引用）
调 foo(右值) → T 推导为 Type  → 参数展开为 Type&&               （右值引用）
```

```cpp
string a = "hello";
foo(a);            // T = string&,  arg = string&  → 不能偷
foo("world");      // T = string,   arg = string&& → 可以偷
foo(std::move(a)); // T = string,   arg = string&& → 可以偷
```

**语义**：我不知道传进来的是什么，保持原样往下传。

---

## 七、std::move —— 无条件转右值

```cpp
string a = "hello";
string&& ref = std::move(a);
// ① std::move 什么都不做——只是一个 static_cast<string&&>(a)
// ② 没有数据被移动，没有资源被转移
// ③ a 的内容没有任何变化（还是 "hello"）
// ④ 编译器从此把 a 当右值看待，后面调移动构造/赋值时才会偷数据
```

严格来说 `std::move` 是个 **cast**，不是个动作。真正的"偷"发生在移动构造函数或移动赋值运算符里。

```cpp
string b = std::move(a);
// 触发 string(string&&) 移动构造:
//   b.ptr = a.ptr;     // 偷走指针
//   b.size = a.size;
//   a.ptr = nullptr;   // 源指针置空
//   a.size = 0;
```

---

## 八、std::forward —— 有条件转发

```cpp
template<typename T>
void wrapper(T&& arg) {
    // forward<T>(arg):
    //   T = string&  → 转成 string&  (保持左值)
    //   T = string   → 转成 string&& (转成右值)
    inner(std::forward<T>(arg));
}

string a = "hello";
wrapper(a);            // T=string&,  forward 保持左值 → inner 收到左值引用
wrapper("world");      // T=string,   forward 转右值  → inner 收到右值引用
wrapper(std::move(a)); // T=string,   forward 转右值  → inner 收到右值引用
```

---

## 九、move vs forward 对比

| | `std::move` | `std::forward<T>` |
|------|-------------|-------------------|
| 做什么 | 左值 → 右值（无条件） | 左值 → 左值 / 右值 → 右值 |
| 用在 | 明确放弃所有权时 | 模板中完美转发 |
| 典型场景 | `return std::move(obj);` | `emplace(std::forward<T>(arg))` |
| 类比 | 直接说 "偷它" | 转述，保持原本语气 |

---

## 十、底层发生了什么

### 拷贝构造（深层复制）

```
拷贝前:
  src: [ptr = 0x1000 → "hello"]    0x1000: h e l l o \0
  dst: [ptr = nullptr]

拷贝:
  dst.ptr = new char[6];                // ① 堆分配
  memcpy(dst.ptr, src.ptr, 6);          // ② 逐字节复制

拷贝后:
  src: [ptr = 0x1000 → "hello"]
  dst: [ptr = 0x2000 → "hello"]        // 两份独立的数据
```

开销：1 次 `new` + 1 次 `memcpy` + src 析构时 1 次 `delete`。

### 移动构造（指针转移）

```
移动前:
  src: [ptr = 0x1000 → "hello"]
  dst: [ptr = nullptr]

移动:
  dst.ptr = src.ptr;                   // ① 拿走指针（8字节赋值）
  src.ptr = nullptr;                   // ② 源置空（8字节赋值）

移动后:
  src: [ptr = nullptr]                 // 空壳，析构时 delete nullptr 安全
  dst: [ptr = 0x1000 → "hello"]        // 直接拥有原数据
```

开销：两次 8 字节指针赋值。O(1)，与数据量无关。

### 从 CPU 指令的角度

```asm
; 拷贝构造（简化）—— 几十条指令 + 函数调用
call    operator new           ; 几百个时钟周期
rep     movsb                  ; 逐字节复制，O(n)

; 移动构造（简化）—— 3 条指令，全在寄存器里
mov     rax, [src]             ; 读指针
mov     [dst], rax             ; 写指针
mov     qword [src], 0         ; 源置空
```

---

## 十一、在 ThreadPool 中的具体应用

```cpp
// 1. AddTask 模板 —— 万能引用 + forward
template<typename T>
void AddTask(T&& task) {
    // T&&: 万能引用。传左值 T=Type&，传右值 T=Type
    pool_->tasks.emplace(std::forward<T>(task));
    // forward: 左进左出（拷贝），右进右出（移动）
}

// 2. 线程取任务 —— std::move
auto task = std::move(pool_->tasks.front());
pool_->tasks.pop();
// front() 返回左值引用，不加 move 会拷贝 function<void()>
// 加了 move 触发移动构造：shared_ptr 指针转移，无引用计数操作

// 3. 移动构造函数
ThreadPool(ThreadPool&&) = default;
// =default 告诉编译器：为这个类生成移动构造
// 内部只有一个 shared_ptr<Pool>，移动它只是指针赋值（引用计数不变）
```

---

## 十二、速查表

| 概念 | 一句话 |
|------|--------|
| 左值 | 有名字，不能偷 |
| 右值 | 没名字，可以偷 |
| 将亡值 | std::move 标记为"马上死"的左值 |
| 左值引用 `T&` | 绑定左值，表示"别偷" |
| 右值引用 `T&&` | 绑定右值，表示"可以偷" |
| 万能引用 `T&&` | 模板中，传什么就是什么 |
| `std::move` | 无条件转右值（只是个类型转换） |
| `std::forward` | 有条件的转发（维持左/右值身份） |
| 移动构造 | 偷资源：指针转移 + 源置空 |
| 拷贝构造 | 深复制：new + memcpy |

---

## 十三、典型踩坑

**1. 右值引用变量本身是左值**

```cpp
void bar(string&& s) {
    string x = s;              // 拷贝！s 有名字
    string y = std::move(s);   // 移动！加了 move
}
```

**2. 不要返回局部变量的右值引用**

```cpp
string&& bad() {        // ❌ 悬垂引用
    string s = "hi";
    return std::move(s);
}  // s 销毁，引用悬空
```

**3. 移动后源对象只剩"析构"**

```cpp
string a = "hello";
string b = std::move(a);   // a 的内容被偷走了，a 现在是空字符串
cout << a;                 // 不保证输出什么（通常为空），但 a 可以安全析构
```

**4. const 不能移动**

```cpp
const string a = "hello";
string b = std::move(a);   // 可以编译，但调的是拷贝构造！
                            // const 右值引用不能绑到 string&&
                            // 回退到了 const string&
```
