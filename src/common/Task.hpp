#pragma once

#include <coroutine>
#include <exception>
#include <utility>

namespace everward {
// One player's stay, from sign-in to leaving, written as a plain function that
// gives the world's thread back at every `co_await Pause{}`. It never runs on
// another thread, so nothing it shares with the world needs a lock.
class [[nodiscard]] Task {
public:
    struct promise_type;
    using Handle=std::coroutine_handle<promise_type>;
    struct promise_type {
        std::coroutine_handle<> caller{};
        std::exception_ptr error{};
        int value{};
        struct Final {
            bool await_ready() const noexcept { return false; }
            std::coroutine_handle<> await_suspend(Handle h) const noexcept {
                auto next=h.promise().caller;
                return next ? next : std::noop_coroutine();
            }
            void await_resume() const noexcept {}
        };
        Task get_return_object() { return Task(Handle::from_promise(*this)); }
        std::suspend_always initial_suspend() const noexcept { return {}; }
        Final final_suspend() const noexcept { return {}; }
        void return_value(int result) { value=result; }
        void unhandled_exception() { error=std::current_exception(); }
    };

    Task(Task&& other) noexcept : task_(std::exchange(other.task_,{})),at_(std::exchange(other.at_,{})) {}
    Task& operator=(Task&& other) noexcept {
        std::swap(task_,other.task_);
        std::swap(at_,other.at_);
        return *this;
    }
    ~Task() { if (task_) task_.destroy(); }

    // For the outermost task only: run until the next pause or the end.
    void resume() {
        auto next=at_ ? std::exchange(at_,{}) : std::coroutine_handle<>(task_);
        paused={};
        next.resume();
        at_=std::exchange(paused,{});
    }
    [[nodiscard]] bool done() const { return task_.done(); }
    [[nodiscard]] int result() const {
        if (task_.promise().error) std::rethrow_exception(task_.promise().error);
        return task_.promise().value;
    }

    auto operator co_await() const noexcept {
        struct Await {
            Handle task;
            bool await_ready() const noexcept { return false; }
            std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) const noexcept {
                task.promise().caller=caller;
                return task;
            }
            int await_resume() const {
                if (task.promise().error) std::rethrow_exception(task.promise().error);
                return task.promise().value;
            }
        };
        return Await{task_};
    }

private:
    friend struct Pause;
    explicit Task(Handle task) : task_(task) {}
    static inline thread_local std::coroutine_handle<> paused{};
    Handle task_{};
    std::coroutine_handle<> at_{}; // the innermost pause
};

struct Pause {
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) const noexcept { Task::paused=h; }
    void await_resume() const noexcept {}
};
} // namespace everward
