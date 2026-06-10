#include "epoller.h"

Epoller::Epoller(int maxEvent)
    : epollFd_(epoll_create(512)),
      events_(maxEvent) {
    assert(epollFd_ >= 0);
}

Epoller::~Epoller() {
    close(epollFd_);
}

bool Epoller::AddFd(int fd, uint32_t events) {
    struct epoll_event ev = {0};
    ev.data.fd = fd;
    ev.events = events;
    return epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &ev) == 0;
}

bool Epoller::ModFd(int fd, uint32_t events) {
    struct epoll_event ev = {0};
    ev.data.fd = fd;
    ev.events = events;
    return epoll_ctl(epollFd_, EPOLL_CTL_MOD, fd, &ev) == 0;
}

bool Epoller::DelFd(int fd) {
    return epoll_ctl(epollFd_, EPOLL_CTL_DEL, fd, nullptr) == 0;
}

int Epoller::Wait(int timeoutMs) {
    return epoll_wait(epollFd_, events_.data(), events_.size(), timeoutMs);
}

int Epoller::GetEventFd(size_t i) const {
    return events_[i].data.fd;
}

uint32_t Epoller::GetEvents(size_t i) const {
    return events_[i].events;
}
