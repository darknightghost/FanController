// Local clangd compatibility shims for GCC 16 C++26 builtins.
#pragma once

template<typename T>
struct ClangdRemoveReference {
    using Type = T;
};

template<typename T>
struct ClangdRemoveReference<T &> {
    using Type = T;
};

template<typename T>
struct ClangdRemoveReference<T &&> {
    using Type = T;
};

#define __remove_reference(T) typename ClangdRemoveReference<T>::Type
