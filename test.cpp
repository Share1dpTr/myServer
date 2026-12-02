#include <iostream>
#include <memory>

class T {
   public:
    int  _a;
    int* _b;

    T(int a, int* b) : _a(a), _b(b) { int __ = 0; }

    T(const T& other) noexcept : _a(other._a), _b(other._b) { std::cout << "1\n"; }

    T(T&& other) noexcept : _a(other._a), _b(other._b) { std::cout << "2\n"; }

    T& operator=(const T& other) noexcept {
        _a = other._a;
        _b = other._b;
        return *this;
    }

    T& operator=(T&& other) noexcept {
        _a = other._a;
        _b = other._b;
        return *this;
    }

    ~T() noexcept {}
};

void f(T t) {}

int main() {
    T test{1, nullptr};
    T _test{1, nullptr};
    // f(test);

    T   test1(test);
    T   test2(std::move(test));
    T&  test3(_test);
    // T& test4(std::move(test));
    // T&& test5(_test);
    T&& test6(std::move(_test));
    return 0;
}