#include <algorithm>
#include <cstring>
#include <iostream>
template <typename T>
class vector {
   public:
    vector(int size = 0) : p(0), m_size(size) { m_v = new T[size]; }
    ~vector() { delete[] m_v; }

    void push_back(T val) {
        if (p >= m_size) { expand(); }
        m_v[p] = val;
        ++p;
    }

    void expand() { reserve(m_size == 0 ? 1 : m_size * 2); }

    void reserve(int new_size) {
        if (new_size <= m_size) { return; }
        auto new_v = new T[new_size];
        std::move(m_v, m_v + p, new_v);
        delete[] m_v;
        m_v    = new_v;
        m_size = new_size;
    }

   private:
    T*  m_v;
    int p;
    int m_size;
};

int main() {
    return 0;
}
