# C++20 等待与所有权探针

[二次审查](../docs/12-second-review.md) · [接口约定 C09](../docs/07-interface-contracts.md)

这个自包含程序只用标准库。在已安装 MSVC v143 的 x64 Native Tools 环境下，将下方第一段保存到临时目录的 probe.cpp。独立构建，不添加到项目，不读取引擎或设备资源。每组运行 100 次。启动栅栏及互斥量使取消与等待有确定的先后关系。

~~~cpp
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <latch>
#include <mutex>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
using namespace std::chrono_literals;
struct ProbeLease {
    bool owns = true;
    ProbeLease() = default;
    ProbeLease(const ProbeLease&) = delete;
    ProbeLease(ProbeLease&& from) noexcept
        : owns(std::exchange(from.owns, false)) {}
};
struct Packet { ProbeLease lease; };
static_assert(!std::is_copy_constructible_v<Packet>);
static_assert(std::is_nothrow_move_constructible_v<Packet>);
static_assert(_MSVC_LANG >= 202002L);

int main() {
    int cancelled=0, simultaneous=0, reentrant=0;
    for (int i=0; i<100; ++i) {
        std::mutex m;
        std::condition_variable_any cv;
        std::latch entered{1};
        bool wokeReady=true, sawStop=false;
        std::jthread worker([&](std::stop_token token) {
            std::unique_lock lk(m);
            entered.count_down();
            wokeReady=cv.wait_until(lk,token,
                std::chrono::steady_clock::now()+2s,[]{return false;});
            sawStop=token.stop_requested();
        });
        entered.wait();
        { std::lock_guard sync(m); }
        if(!worker.request_stop() || worker.request_stop()) return 1;
        worker.join();
        if(wokeReady || !sawStop) return 2;
        ++cancelled;
        std::stop_source src;
        auto token=src.get_token();
        const auto caller=std::this_thread::get_id();
        std::atomic<bool> ranHere{false};
        std::stop_callback cb(token,[&]() noexcept {
            ranHere.store(std::this_thread::get_id()==caller);
        });
        if(!src.request_stop() || !ranHere.load()) return 3;
        ++reentrant;
        std::unique_lock lk(m);
        const bool ready=cv.wait_until(lk,token,
            std::chrono::steady_clock::now()+2s,[]{return true;});
        if(!ready || !token.stop_requested()) return 4;
        ++simultaneous;
        Packet a;
        Packet b(std::move(a));
        if(a.lease.owns || !b.lease.owns) return 5;
    }
    std::cout<<"MSC="<<_MSC_VER<<" lang="<<_MSVC_LANG
             <<" cancelled="<<cancelled<<" simultaneous="<<simultaneous
             <<" inlineCallback="<<reentrant<<"\n";
}
~~~

~~~text
cl.exe /nologo /W4 /WX /EHsc /permissive- /std:c++20 /Od probe.cpp /Fe:probe-od.exe
probe-od.exe
cl.exe /nologo /W4 /WX /EHsc /permissive- /std:c++20 /O2 probe.cpp /Fe:probe-o2.exe
probe-o2.exe
~~~

预期两个程序返回 0。_MSC_VER 依工具集版本而定。2026-12-22 在本机的两次输出相同。

~~~text
MSC=1938 lang=202002 cancelled=100 simultaneous=100 inlineCallback=100
~~~

退出 1 表示首次或重复停止的布尔值不符合预期，2 表示谓词始终为假时的停止路径异常，3 表示已注册回调没有在本次停止请求者线程内执行，4 表示同时为真的边界未复现，5 表示移动源仍持所有权或目标未持有。这里的 `simultaneous` 构造“已停止且谓词为真”的确定状态，不靠概率重现数据竞争。探针未测试完整的双槽队列、锁竞争表现、GPU 或系统级死锁。

核对依据为 C++ 工作草案中的 [jthread 析构](https://eel.is/c++draft/thread.jthread.cons)、[带停止令牌的条件变量等待](https://eel.is/c++draft/thread.condvarany.intwait)和[停止请求与回调](https://eel.is/c++draft/thread.stoptoken)。这里只使用已在本机 C++20 配置实际编译的 API。
