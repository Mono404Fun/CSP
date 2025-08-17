#pragma once

#include <atomic>
#include <cstddef>
#include <memory>       // for default_delete
#include <new>          // placement new
#include <stdexcept>    // logic_error (optional)
#include <type_traits>  // remove_extent_t, is_convertible_v, aligned_storage_t
#include <utility>      // exchange, move, swap

namespace custom {

template <typename T, typename Deleter> class UniquePointer;
template <typename T> class SharedPointer;
template <typename T> class WeakPointer;

//----------------------- Control Blocks -----------------------

struct ControlBlockBase {
    std::atomic<std::size_t> shared_count{1}; // number of shared owners
    std::atomic<std::size_t> weak_count{0};   // number of weak observers

    virtual ~ControlBlockBase() = default;
    virtual void dispose() noexcept = 0;  // destroy managed object
    virtual void destroy() noexcept = 0;  // delete control block itself

    // Increment shared_count only if non-zero; used by WeakPointer::lock()
    bool try_add_shared() noexcept {
        auto c = shared_count.load(std::memory_order_acquire);
        while (c != 0) {
            if (shared_count.compare_exchange_weak(
                    c, c + 1,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return true;
            }
            // c reloaded by CAS failure; loop
        }
        return false;
    }
};

template <typename T, typename Deleter>
struct ControlBlock : ControlBlockBase {
    T* ptr;
    Deleter deleter;

    ControlBlock(T* p, Deleter d) noexcept
        : ptr(p), deleter(std::move(d)) {}

    void dispose() noexcept override {
        if (ptr) { deleter(ptr); ptr = nullptr; }
    }
    void destroy() noexcept override { delete this; }
};

// Single-allocation control block for MakeShared
template <typename T>
struct MakeSharedControlBlock : ControlBlockBase {
    alignas(T) unsigned char storage[sizeof(T)];

    template <typename... Args>
    explicit MakeSharedControlBlock(Args&&... args) {
        ::new (static_cast<void*>(storage)) T(std::forward<Args>(args)...);
    }

    T* get() noexcept { return reinterpret_cast<T*>(storage); }

    void dispose() noexcept override { get()->~T(); }
    void destroy() noexcept override { delete this; }
};

//----------------------- UniquePointer -----------------------

template <typename T, typename Deleter = std::default_delete<T>>
class UniquePointer {
private:
    T* ptr_ = nullptr;
    Deleter deleter_{};

public:
    constexpr UniquePointer() noexcept = default;
    constexpr UniquePointer(std::nullptr_t) noexcept {}

    explicit UniquePointer(T* p) noexcept : ptr_(p) {}
    UniquePointer(T* p, Deleter d) noexcept : ptr_(p), deleter_(std::move(d)) {}

    // move only
    UniquePointer(UniquePointer&& other) noexcept
        : ptr_(std::exchange(other.ptr_, nullptr)),
          deleter_(std::move(other.deleter_)) {}

    template <typename U, typename E,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*> &&
                                          std::is_convertible_v<E, Deleter>>>
    UniquePointer(UniquePointer<U, E>&& other) noexcept
        : ptr_(std::exchange(other.ptr_, nullptr)),
          deleter_(std::move(other.deleter_)) {}

    UniquePointer(const UniquePointer&) = delete;
    UniquePointer& operator=(const UniquePointer&) = delete;

    UniquePointer& operator=(UniquePointer&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = std::exchange(other.ptr_, nullptr);
            deleter_ = std::move(other.deleter_);
        }
        return *this;
    }

    UniquePointer& operator=(std::nullptr_t) noexcept {
        reset();
        return *this;
    }

    ~UniquePointer() { reset(); }

    T* release() noexcept { return std::exchange(ptr_, nullptr); }

    void reset(T* p = nullptr) noexcept {
        T* old = std::exchange(ptr_, p);
        if (old) deleter_(old);
    }

    void swap(UniquePointer& other) noexcept {
        using std::swap;
        swap(ptr_, other.ptr_);
        swap(deleter_, other.deleter_);
    }

    T* get() const noexcept { return ptr_; }
    Deleter& get_deleter() noexcept { return deleter_; }
    const Deleter& get_deleter() const noexcept { return deleter_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    T& operator*() const { return *ptr_; }               // UB if null, like std::unique_ptr
    T* operator->() const noexcept { return ptr_; }

    // Array indexing only when T is an array type
    template <typename U = T>
    std::enable_if_t<std::is_array_v<U>, std::remove_extent_t<T>&>
    operator[](std::size_t i) const {
        return ptr_[i];
    }
};

template <typename T, typename... Args>
UniquePointer<T> MakeUnique(Args&&... args) {
    return UniquePointer<T>(new T(std::forward<Args>(args)...));
}

template <typename T>
UniquePointer<T[]> MakeUniqueArray(std::size_t n) {
    using Elem = std::remove_extent_t<T>;
    return UniquePointer<T[]>(new Elem[n]());
}

// nullptr comparisons
template <typename T>
bool operator==(const UniquePointer<T>& p, std::nullptr_t) noexcept { return p.get() == nullptr; }
template <typename T>
bool operator==(std::nullptr_t, const UniquePointer<T>& p) noexcept { return p.get() == nullptr; }
template <typename T>
bool operator!=(const UniquePointer<T>& p, std::nullptr_t) noexcept { return p.get() != nullptr; }
template <typename T>
bool operator!=(std::nullptr_t, const UniquePointer<T>& p) noexcept { return p.get() != nullptr; }

template <typename T, typename D>
void swap(UniquePointer<T, D>& a, UniquePointer<T, D>& b) noexcept { a.swap(b); }

//----------------------- SharedPointer -----------------------

template <typename T>
class SharedPointer {
    template <typename U> friend class SharedPointer;
    template <typename U> friend class WeakPointer;

private:
    T* ptr_ = nullptr;
    ControlBlockBase* control_block_ = nullptr;

    void increment() noexcept {
        if (control_block_) {
            control_block_->shared_count.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void decrement() noexcept {
        if (!control_block_) return;
        if (control_block_->shared_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            // last shared owner disposes the object
            control_block_->dispose();
            // if no weak observers, delete control block
            if (control_block_->weak_count.load(std::memory_order_acquire) == 0) {
                control_block_->destroy();
            }
        }
    }

public:
    // ctors
    constexpr SharedPointer() noexcept = default;

    explicit SharedPointer(T* ptr)
        : ptr_(ptr) {
        try {
            control_block_ = new ControlBlock<T, std::default_delete<T>>(ptr, std::default_delete<T>{});
        } catch (...) {
            std::default_delete<T>{}(ptr);
            throw;
        }
    }

    template <typename Deleter>
    SharedPointer(T* ptr, Deleter d)
        : ptr_(ptr) {
        try {
            control_block_ = new ControlBlock<T, Deleter>(ptr, std::move(d));
        } catch (...) {
            Deleter tmp = std::move(d);
            tmp(ptr);
            throw;
        }
    }

    // Copy
    SharedPointer(const SharedPointer& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) { increment(); }

    template <typename U,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    SharedPointer(const SharedPointer<U>& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) { increment(); }

    // Move
    SharedPointer(SharedPointer&& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) {
        other.ptr_ = nullptr; other.control_block_ = nullptr;
    }

    template <typename U,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    SharedPointer(SharedPointer<U>&& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) {
        other.ptr_ = nullptr; other.control_block_ = nullptr;
    }

    // Aliasing constructor (shares ownership, different pointer)
    template <typename U,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    SharedPointer(const SharedPointer<U>& other, T* alias) noexcept
        : ptr_(alias), control_block_(other.control_block_) { increment(); }

    ~SharedPointer() { decrement(); }

    // Assign
    SharedPointer& operator=(const SharedPointer& other) noexcept {
        if (this != &other) {
            decrement();
            ptr_ = other.ptr_;
            control_block_ = other.control_block_;
            increment();
        }
        return *this;
    }

    SharedPointer& operator=(SharedPointer&& other) noexcept {
        if (this != &other) {
            decrement();
            ptr_ = other.ptr_;
            control_block_ = other.control_block_;
            other.ptr_ = nullptr; other.control_block_ = nullptr;
        }
        return *this;
    }

    // Observers
    T* get() const noexcept { return ptr_; }
    T& operator*() const { return *ptr_; }                 // UB if null (matches std)
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    std::size_t use_count() const noexcept {
        return control_block_ ? control_block_->shared_count.load(std::memory_order_relaxed) : 0;
    }

    // Modifiers
    void reset() noexcept {
        decrement();
        ptr_ = nullptr;
        control_block_ = nullptr;
    }

    void reset(T* p) {
        SharedPointer tmp(p);
        swap(tmp);
    }

    void swap(SharedPointer& other) noexcept {
        using std::swap;
        swap(ptr_, other.ptr_);
        swap(control_block_, other.control_block_);
    }
};

// nullptr comparisons
template <typename T>
bool operator==(const SharedPointer<T>& p, std::nullptr_t) noexcept { return p.get() == nullptr; }
template <typename T>
bool operator==(std::nullptr_t, const SharedPointer<T>& p) noexcept { return p.get() == nullptr; }
template <typename T>
bool operator!=(const SharedPointer<T>& p, std::nullptr_t) noexcept { return p.get() != nullptr; }
template <typename T>
bool operator!=(std::nullptr_t, const SharedPointer<T>& p) noexcept { return p.get() != nullptr; }

template <typename T>
void swap(SharedPointer<T>& a, SharedPointer<T>& b) noexcept { a.swap(b); }

// MakeShared with single allocation
template <typename T, typename... Args>
SharedPointer<T> MakeShared(Args&&... args) {
    auto* cb = new MakeSharedControlBlock<T>(std::forward<Args>(args)...);
    SharedPointer<T> sp;
    sp.ptr_ = cb->get();
    sp.control_block_ = cb;
    return sp;
}

// Cast helpers using aliasing constructor (like std::shared_ptr)
template <typename T, typename U>
SharedPointer<T> StaticPointerCast(const SharedPointer<U>& sp) {
    return SharedPointer<T>(sp, static_cast<T*>(sp.get()));
}
template <typename T, typename U>
SharedPointer<T> DynamicPointerCast(const SharedPointer<U>& sp) {
    if (auto p = dynamic_cast<T*>(sp.get())) return SharedPointer<T>(sp, p);
    return SharedPointer<T>();
}
template <typename T, typename U>
SharedPointer<T> ConstPointerCast(const SharedPointer<U>& sp) {
    return SharedPointer<T>(sp, const_cast<T*>(sp.get()));
}
template <typename T, typename U>
SharedPointer<T> ReinterpretPointerCast(const SharedPointer<U>& sp) {
    return SharedPointer<T>(sp, reinterpret_cast<T*>(sp.get()));
}

//----------------------- WeakPointer -----------------------

template <typename T>
class WeakPointer {
private:
    T* ptr_ = nullptr;
    ControlBlockBase* control_block_ = nullptr;

    void increment_weak() noexcept {
        if (control_block_) {
            control_block_->weak_count.fetch_add(1, std::memory_order_relaxed);
        }
    }
    void decrement_weak() noexcept {
        if (!control_block_) return;
        if (control_block_->weak_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            // last weak observer: if no shared owners, delete control block
            if (control_block_->shared_count.load(std::memory_order_acquire) == 0) {
                control_block_->destroy();
            }
        }
    }

public:
    constexpr WeakPointer() noexcept = default;

    // from SharedPointer
    WeakPointer(const SharedPointer<T>& sp) noexcept
        : ptr_(sp.ptr_), control_block_(sp.control_block_) { increment_weak(); }

    // copy/move
    WeakPointer(const WeakPointer& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) { increment_weak(); }

    template <typename U,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    WeakPointer(const WeakPointer<U>& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) { increment_weak(); }

    WeakPointer(WeakPointer&& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) {
        other.ptr_ = nullptr; other.control_block_ = nullptr;
    }

    template <typename U,
              typename = std::enable_if_t<std::is_convertible_v<U*, T*>>>
    WeakPointer(WeakPointer<U>&& other) noexcept
        : ptr_(other.ptr_), control_block_(other.control_block_) {
        other.ptr_ = nullptr; other.control_block_ = nullptr;
    }

    ~WeakPointer() { decrement_weak(); }

    WeakPointer& operator=(const WeakPointer& other) noexcept {
        if (this != &other) {
            decrement_weak();
            ptr_ = other.ptr_;
            control_block_ = other.control_block_;
            increment_weak();
        }
        return *this;
    }

    WeakPointer& operator=(WeakPointer&& other) noexcept {
        if (this != &other) {
            decrement_weak();
            ptr_ = other.ptr_;
            control_block_ = other.control_block_;
            other.ptr_ = nullptr; other.control_block_ = nullptr;
        }
        return *this;
    }

    WeakPointer& operator=(const SharedPointer<T>& sp) noexcept {
        decrement_weak();
        ptr_ = sp.ptr_;
        control_block_ = sp.control_block_;
        increment_weak();
        return *this;
    }

    void reset() noexcept {
        decrement_weak();
        ptr_ = nullptr;
        control_block_ = nullptr;
    }

    void swap(WeakPointer& other) noexcept {
        using std::swap;
        swap(ptr_, other.ptr_);
        swap(control_block_, other.control_block_);
    }

    std::size_t use_count() const noexcept {
        return control_block_ ? control_block_->shared_count.load(std::memory_order_relaxed) : 0;
    }

    bool expired() const noexcept { return use_count() == 0; }

    SharedPointer<T> lock() const noexcept {
        SharedPointer<T> result;
        if (control_block_ && control_block_->try_add_shared()) {
            result.ptr_ = ptr_;
            result.control_block_ = control_block_;
        }
        return result;
    }
};

template <typename T>
void swap(WeakPointer<T>& a, WeakPointer<T>& b) noexcept { a.swap(b); }

} // namespace custom
