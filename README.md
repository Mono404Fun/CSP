# 🧠 CSP: Custom Smart Pointers

*Custom C++ smart pointers made with love by Monoal for fun using modern **C++23**.* ✨

## ⚙️ Core Features

General features that all three smart pointers have:

- ✅ **Generic type** with custom **deleter** support.
- ✅ Support for **Polymorphism**.
- ✅ Assignement, dereference, access and bool operators.
- ✅ Array specialization.
- ✅ **Safe**, **readable** and **clean** code.
- ✅ Smart error handling.
- ✅ Included functions: **get(),  get_deleter(), swap(), reset(), release().**
- ✅ Deleted Lvalues, Rvalue handling. (UniquePointer)
- ✅ Reference counting with ControlBlockBase and ControlBlock for security and readability. (SharedPointer & WeakPointer)
- ✅ Included factory functions for each SP, with array support.
- ✅ Included static/dynamic casting functions for smart pointers.
- ✅ Included: **!=** & **==** comparision operators for smart pointers, with handling for null pointer comparision.

## 🔥 Why this repository?  

This repository is made as an experience to know how different C++ smart pointers work under the hood. It can be useful for beginners or intermediats who want to learn **Classes, Polymorphism, Templates & Generic Types, Dynamic Memory Allocation, Using Atomics & Mutexts (Multithreading)** and even how to make a readable, clean, and organized C++ codes.

## 💪 How to use the project

You can use this project by following these steps:

1. Copy the **.hpp** header file and the **.cpp** source file into your main project folder.
2. Use the #include pre-processor directive to include the **custom.hpp** file into your working directory.
3. You can access the three smart pointer classes (UniquePointer, SharedPointer and WeakPointer), which are located inside the **custom** namespace by using the **::** operator:

```cpp
auto unique_ptr = custom::UniquePointer(new int(10));
```

or by the "**using**" keyword, so you will be able to use the class names directly without the "**custom**" namespace and the **::** operator:

```cpp
using namespace custom;

int main()
{
    auto unique_ptr = UniquePointer(new int(10)); // We used UniquePointer directly here
    return 0;
}
```
