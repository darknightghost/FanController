#pragma once

#include <base/collection/linked_list.h> // NOLINT(misc-header-include-cycle)

#include <base/diagnostics/abort.h>
#include <base/memory/allocator.h>
#include <base/memory/placement_new.h>

namespace base::collection {

/** @brief Creates an empty handle. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::NodeHandle::NodeHandle() noexcept : m_node(nullptr)
{}

/** @brief Transfers the held node and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::NodeHandle::NodeHandle(NodeHandle &&other) noexcept :
    m_node(other.m_node)
{
    other.m_node = nullptr;
}

/** @brief Frees the held node, then takes the source's node. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::NodeHandle &
    LinkedList<T>::NodeHandle::operator=(NodeHandle &&other) noexcept
{
    if (this != &other) {
        // Release the previously held node.
        if (m_node != nullptr) {
            m_node->~Node();
            base::memory::deallocate(m_node);
        }

        // Take the source node and clear it.
        m_node       = other.m_node;
        other.m_node = nullptr;
    }
    return *this;
}

/** @brief Frees the held node when non-empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::NodeHandle::~NodeHandle() noexcept
{
    if (m_node != nullptr) {
        m_node->~Node();
        base::memory::deallocate(m_node);
    }
}

/** @brief Reports whether a detached node is held. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::NodeHandle::operator bool() const noexcept
{
    return m_node != nullptr;
}

/** @brief Returns the held node's value. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T &LinkedList<T>::NodeHandle::value() noexcept
{
    return m_node->value;
}

/** @brief Returns the held node's value. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
const T &LinkedList<T>::NodeHandle::value() const noexcept
{
    return m_node->value;
}

/** @brief Creates an end iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::Iterator::Iterator() noexcept : m_node(nullptr)
{}

/** @brief Returns the current element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T &LinkedList<T>::Iterator::operator*() const noexcept
{
    return m_node->value;
}

/** @brief Returns a pointer to the current element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *LinkedList<T>::Iterator::operator->() const noexcept
{
    return &m_node->value;
}

/** @brief Advances to the next element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator &LinkedList<T>::Iterator::operator++() noexcept
{
    m_node = m_node->next;
    return *this;
}

/** @brief Advances to the next element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator
    LinkedList<T>::Iterator::operator++(int) noexcept
{
    Iterator previous = *this;
    ++(*this);
    return previous;
}

/** @brief Compares two iterators. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool LinkedList<T>::Iterator::operator==(Iterator other) const noexcept
{
    return m_node == other.m_node;
}

/** @brief Compares two iterators. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool LinkedList<T>::Iterator::operator!=(Iterator other) const noexcept
{
    return m_node != other.m_node;
}

/** @brief Creates an end iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::ConstIterator::ConstIterator() noexcept : m_node(nullptr)
{}

/** @brief Returns the current element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
const T &LinkedList<T>::ConstIterator::operator*() const noexcept
{
    return m_node->value;
}

/** @brief Returns a pointer to the current element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
const T *LinkedList<T>::ConstIterator::operator->() const noexcept
{
    return &m_node->value;
}

/** @brief Advances to the next element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::ConstIterator &
    LinkedList<T>::ConstIterator::operator++() noexcept
{
    m_node = m_node->next;
    return *this;
}

/** @brief Advances to the next element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::ConstIterator
    LinkedList<T>::ConstIterator::operator++(int) noexcept
{
    ConstIterator previous = *this;
    ++(*this);
    return previous;
}

/** @brief Compares two iterators. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool LinkedList<T>::ConstIterator::operator==(
    ConstIterator other) const noexcept
{
    return m_node == other.m_node;
}

/** @brief Compares two iterators. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool LinkedList<T>::ConstIterator::operator!=(
    ConstIterator other) const noexcept
{
    return m_node != other.m_node;
}

/** @brief Creates an empty list. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::LinkedList() noexcept :
    m_head(nullptr), m_tail(nullptr), m_size(0)
{}

/** @brief Transfers all nodes and leaves the source empty. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::LinkedList(LinkedList &&other) noexcept :
    m_head(other.m_head), m_tail(other.m_tail), m_size(other.m_size)
{
    // Clear the moved-from header fields.
    other.m_head = nullptr;
    other.m_tail = nullptr;
    other.m_size = 0;
}

/** @brief Frees the current nodes, then transfers the source's nodes. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T> &LinkedList<T>::operator=(LinkedList &&other) noexcept
{
    if (this != &other) {
        // Free the nodes currently owned by this list.
        clear();

        // Take the source header and clear it.
        m_head       = other.m_head;
        m_tail       = other.m_tail;
        m_size       = other.m_size;
        other.m_head = nullptr;
        other.m_tail = nullptr;
        other.m_size = 0;
    }
    return *this;
}

/** @brief Frees every node when the list is destroyed. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
LinkedList<T>::~LinkedList() noexcept
{
    clear();
}

/** @brief Reports whether the list has no elements. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
bool LinkedList<T>::empty() const noexcept
{
    return m_size == 0;
}

/** @brief Returns the element count. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
base::types::U32 LinkedList<T>::size() const noexcept
{
    return m_size;
}

/** @brief Returns the first element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *LinkedList<T>::front() noexcept
{
    return m_head != nullptr ? &m_head->value : nullptr;
}

/** @brief Returns the first element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
const T *LinkedList<T>::front() const noexcept
{
    return m_head != nullptr ? &m_head->value : nullptr;
}

/** @brief Returns the last element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
T *LinkedList<T>::back() noexcept
{
    return m_tail != nullptr ? &m_tail->value : nullptr;
}

/** @brief Returns the last element. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
const T *LinkedList<T>::back() const noexcept
{
    return m_tail != nullptr ? &m_tail->value : nullptr;
}

/** @brief Returns the first mutable iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator LinkedList<T>::begin() noexcept
{
    Iterator iterator;
    iterator.m_node = m_head;
    return iterator;
}

/** @brief Returns the past-the-end mutable iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator LinkedList<T>::end() noexcept
{
    return Iterator();
}

/** @brief Returns the const first iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::ConstIterator LinkedList<T>::begin() const noexcept
{
    ConstIterator iterator;
    iterator.m_node = m_head;
    return iterator;
}

/** @brief Returns the const past-the-end iterator. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::ConstIterator LinkedList<T>::end() const noexcept
{
    return ConstIterator();
}

/** @brief Allocates one detached node holding `value`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::NodeHandle LinkedList<T>::create_node(T value) noexcept
{
    // Allocate storage and construct the node in place.
    Node *node = static_cast<Node *>(base::memory::allocate(sizeof(Node)));
    ::new (static_cast<void *>(node))
        Node {static_cast<T &&>(value), nullptr, nullptr};

    // Wrap the node in a detached handle.
    NodeHandle handle;
    handle.m_node = node;
    return handle;
}

/** @brief Allocates one node and appends it. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void LinkedList<T>::push_back(T value) noexcept
{
    attach_back(create_node(static_cast<T &&>(value)));
}

/** @brief Allocates one node and prepends it. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void LinkedList<T>::push_front(T value) noexcept
{
    attach_front(create_node(static_cast<T &&>(value)));
}

/** @brief Appends one detached node and clears its handle. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void LinkedList<T>::attach_back(NodeHandle &&node) noexcept
{
    // Reject an empty handle.
    if (node.m_node == nullptr) {
        base::diagnostics::abort();
    }

    // Link the node after the current tail.
    Node *attached     = node.m_node;
    attached->previous = m_tail;
    attached->next     = nullptr;
    if (m_tail != nullptr) {
        m_tail->next = attached;
    } else {
        m_head = attached;
    }

    // Commit the tail, size and handle ownership.
    m_tail = attached;
    ++m_size;
    node.m_node = nullptr;
}

/** @brief Prepends one detached node and clears its handle. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void LinkedList<T>::attach_front(NodeHandle &&node) noexcept
{
    // Reject an empty handle.
    if (node.m_node == nullptr) {
        base::diagnostics::abort();
    }

    // Link the node before the current head.
    Node *attached     = node.m_node;
    attached->previous = nullptr;
    attached->next     = m_head;
    if (m_head != nullptr) {
        m_head->previous = attached;
    } else {
        m_tail = attached;
    }

    // Commit the head, size and handle ownership.
    m_head = attached;
    ++m_size;
    node.m_node = nullptr;
}

/** @brief Inserts one detached node before `position`. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator
    LinkedList<T>::insert_before(Iterator position, NodeHandle &&node) noexcept
{
    // Reject an empty handle.
    if (node.m_node == nullptr) {
        base::diagnostics::abort();
    }

    // Append when inserting at end().
    if (position.m_node == nullptr) {
        Node *attached = node.m_node;
        attach_back(static_cast<NodeHandle &&>(node));
        Iterator iterator;
        iterator.m_node = attached;
        return iterator;
    }

    // Link the node before the position node.
    Node *attached     = node.m_node;
    Node *next         = position.m_node;
    Node *previous     = next->previous;
    attached->previous = previous;
    attached->next     = next;
    next->previous     = attached;
    if (previous != nullptr) {
        previous->next = attached;
    } else {
        m_head = attached;
    }

    // Commit the size, handle ownership and returned iterator.
    ++m_size;
    node.m_node = nullptr;
    Iterator iterator;
    iterator.m_node = attached;
    return iterator;
}

/** @brief Unlinks one node and frees it immediately. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::Iterator
    LinkedList<T>::erase(Iterator position) noexcept
{
    // Reject end().
    if (position.m_node == nullptr) {
        base::diagnostics::abort();
    }

    // Unlink the node from its neighbors.
    Node *node = position.m_node;
    Node *next = node->next;
    Node *prev = node->previous;
    if (prev != nullptr) {
        prev->next = next;
    } else {
        m_head = next;
    }
    if (next != nullptr) {
        next->previous = prev;
    } else {
        m_tail = prev;
    }

    // Destroy the node and return its successor.
    --m_size;
    node->~Node();
    base::memory::deallocate(node);
    Iterator iterator;
    iterator.m_node = next;
    return iterator;
}

/** @brief Unlinks one node without freeing it. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
typename LinkedList<T>::NodeHandle
    LinkedList<T>::detach(Iterator position) noexcept
{
    // Reject end().
    if (position.m_node == nullptr) {
        base::diagnostics::abort();
    }

    // Unlink the node from its neighbors.
    Node *node = position.m_node;
    Node *next = node->next;
    Node *prev = node->previous;
    if (prev != nullptr) {
        prev->next = next;
    } else {
        m_head = next;
    }
    if (next != nullptr) {
        next->previous = prev;
    } else {
        m_tail = prev;
    }

    // Reset the node links and return it in a handle.
    --m_size;
    node->previous = nullptr;
    node->next     = nullptr;
    NodeHandle handle;
    handle.m_node = node;
    return handle;
}

/** @brief Unlinks and frees every node. */
template<typename T>
    requires(! base::traits::IsVoid<T>)
void LinkedList<T>::clear() noexcept
{
    // Free nodes following the next links.
    Node *node = m_head;
    while (node != nullptr) {
        Node *next = node->next;
        node->~Node();
        base::memory::deallocate(node);
        node = next;
    }

    // Reset the list header.
    m_head = nullptr;
    m_tail = nullptr;
    m_size = 0;
}

} // namespace base::collection
