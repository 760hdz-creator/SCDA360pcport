// Microsoft::WRL::ComPtr subset for the Linux build (DXVK native has no WRL). Only what the
// renderer and overlay use: Get, GetAddressOf, ReleaseAndGetAddressOf, Reset, As, operator&
// (releases, then yields T**), copy/move, comparison with nullptr.
#pragma once
#include <windows.h> // DXVK native: IUnknown, __uuidof
#include <cstddef>
#include <memory>
#include <utility>

namespace Microsoft::WRL
{
template <class T>
class ComPtr
{
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    ComPtr(T* p) : m_p(p) { AddRef(); }
    ComPtr(const ComPtr& o) : m_p(o.m_p) { AddRef(); }
    ComPtr(ComPtr&& o) noexcept : m_p(o.m_p) { o.m_p = nullptr; }
    template <class U>
    ComPtr(const ComPtr<U>& o) : m_p(o.Get()) { AddRef(); }
    ~ComPtr() { Release(); }

    ComPtr& operator=(const ComPtr& o)
    {
        if (m_p != o.m_p)
        {
            T* old = m_p;
            m_p = o.m_p;
            AddRef();
            if (old)
                old->Release();
        }
        return *this;
    }
    ComPtr& operator=(ComPtr&& o) noexcept
    {
        if (this != std::addressof(o))
        {
            Release();
            m_p = o.m_p;
            o.m_p = nullptr;
        }
        return *this;
    }
    ComPtr& operator=(T* p)
    {
        if (m_p != p)
        {
            T* old = m_p;
            m_p = p;
            AddRef();
            if (old)
                old->Release();
        }
        return *this;
    }
    ComPtr& operator=(std::nullptr_t)
    {
        Release();
        return *this;
    }

    T* Get() const { return m_p; }
    T* operator->() const { return m_p; }
    explicit operator bool() const { return m_p != nullptr; }
    T* const* GetAddressOf() const { return &m_p; }
    T** GetAddressOf() { return &m_p; }
    T** ReleaseAndGetAddressOf()
    {
        Release();
        return &m_p;
    }
    void Reset() { Release(); }
    T* Detach()
    {
        T* p = m_p;
        m_p = nullptr;
        return p;
    }
    void Attach(T* p)
    {
        Release();
        m_p = p;
    }
    template <class U>
    HRESULT As(ComPtr<U>* out) const
    {
        return m_p->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out->ReleaseAndGetAddressOf()));
    }

    // &ptr releases what it holds and hands out its slot (WRL's ComPtrRef, reduced to T**).
    T** operator&() { return ReleaseAndGetAddressOf(); }
    template <class U>
    HRESULT As(U** out) const
    {
        return m_p->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out));
    }

    friend bool operator==(const ComPtr& a, std::nullptr_t) { return a.m_p == nullptr; }
    friend bool operator!=(const ComPtr& a, std::nullptr_t) { return a.m_p != nullptr; }
    friend bool operator==(const ComPtr& a, const ComPtr& b) { return a.m_p == b.m_p; }

private:
    void AddRef()
    {
        if (m_p)
            m_p->AddRef();
    }
    void Release()
    {
        if (T* p = m_p)
        {
            m_p = nullptr;
            p->Release();
        }
    }
    T* m_p = nullptr;
};
} // namespace Microsoft::WRL
