#include "heaptimer.h"

void HeapTimer::SwapNode_(size_t i, size_t j) {
    std::swap(heap_[i], heap_[j]);
    ref_[heap_[i].id] = i;
    ref_[heap_[j].id] = j;
}

void HeapTimer::siftup_(size_t i) {
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (heap_[parent] > heap_[i]) {
            SwapNode_(i, parent);
            i = parent;
        } else {
            break;
        }
    }
}

bool HeapTimer::siftdown_(size_t i, size_t n) {
    bool moved = false;
    while (2 * i + 1 < n) {
        size_t smallest = i;
        if (heap_[2 * i + 1] < heap_[smallest]) {
            smallest = 2 * i + 1;
        }
        if (2 * i + 2 < n && heap_[2 * i + 2] < heap_[smallest]) {
            smallest = 2 * i + 2;
        }
        if (smallest == i) break;
        SwapNode_(i, smallest);
        i = smallest;
        moved = true;
    }
    return moved;
}

void HeapTimer::add(int id, int timeOut, const TimeoutCallBack& cb) {
    if (ref_.count(id)) {
        size_t i = ref_[id];
        heap_[i].expires = Clock::now() + MS(timeOut);
        heap_[i].cb = cb;
        if (!siftdown_(i, heap_.size())) {
            siftup_(i);
        }
    } else {
        ref_[id] = heap_.size();
        heap_.push_back({id, Clock::now() + MS(timeOut), cb});
        siftup_(heap_.size() - 1);
    }
}

void HeapTimer::adjust(int id, int newExpires) {
    size_t i = ref_[id];
    heap_[i].expires = Clock::now() + MS(newExpires);
    siftdown_(i, heap_.size());
}

void HeapTimer::del_(size_t i) {
    if (i >= heap_.size()) return;

    int deleteId = heap_[i].id;       // 先记住要删的 id
    size_t last = heap_.size() - 1;
    if (i < last) {
        SwapNode_(i, last);           // 要删的和最后一个交换
        heap_.pop_back();             // 删掉（原 i 现在在 last，被销毁）
        ref_.erase(deleteId);         // 用保存的 id，安全
        if (!siftdown_(i, heap_.size())) {
            siftup_(i);               // 调整交换上来的元素
        }
    } else {
        ref_.erase(deleteId);
        heap_.pop_back();
    }
}

void HeapTimer::doWork(int id) {
    if (!ref_.count(id)) return;
    del_(ref_[id]);
}

void HeapTimer::pop() {
    if (heap_.empty()) return;
    del_(0);
}

void HeapTimer::clear() {
    ref_.clear();
    heap_.clear();
}

void HeapTimer::tick() {
    while (!heap_.empty()) {
        TimerNode& node = heap_.front();
        if (std::chrono::duration_cast<MS>(node.expires - Clock::now()).count() > 0) {
            break;
        }
        node.cb();
        pop();
    }
}

int HeapTimer::GetNextTick() {
    if (heap_.empty()) return -1;
    int ms = std::chrono::duration_cast<MS>(heap_.front().expires - Clock::now()).count();
    return ms < 0 ? 0 : ms;
}
