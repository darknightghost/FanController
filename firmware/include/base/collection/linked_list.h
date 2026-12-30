#pragma once

#include <base/traits/type_traits.h>

#include <base/types/types.h>

namespace base::collection {

/**
 * @brief   A non-intrusive doubly linked list owning heap-allocated nodes.
 *
 * @note    `T` contains no list links; each element lives in a separate node
 *          allocated through the `base` heap. Copying is deleted; moving
 *          transfers the nodes and leaves the source empty. Element references
 *          and iterators stay valid across moves and until the element is
 *          erased or detached, or its node is freed by clear, move assignment
 *          or list destruction. Allocation exhaustion is the `base` allocator
 *          defect.
 *
 * @tparam  T Element type stored in each node.
 */
template<typename T>
    requires(! base::traits::IsVoid<T>)
class LinkedList {
    struct Node;

  public:
    /**
     * @brief   Move-only owner of one detached list node.
     *
     * @note    `create_node` and `detach` produce a handle, and `attach_back`,
     *          `attach_front` and `insert_before` consume it. Destroying or
     *          assigning over a non-empty handle frees its node without
     *          allocating; that release must run outside a critical section.
     */
    class NodeHandle {
      public:
        // Lifetime.
        /**
         * @brief   Creates an empty handle.
         */
        NodeHandle() noexcept;
        NodeHandle(const NodeHandle &)            = delete;
        NodeHandle &operator=(const NodeHandle &) = delete;

        /**
         * @brief           Transfers the held node and leaves the source empty.
         *
         * @param[in, out]  other   Handle to move from.
         */
        NodeHandle(NodeHandle &&other) noexcept;

        /**
         * @brief           Frees the held node, then takes the source's node.
         *
         * @note            Frees this handle's node when non-empty; must run
         *                  outside a critical section.
         *
         * @param[in, out]  other   Handle to move from; left empty.
         *
         * @return          A reference to this handle.
         */
        NodeHandle &operator=(NodeHandle &&other) noexcept;

        /**
         * @brief   Frees the held node when non-empty.
         *
         * @note    Frees one node; must run outside a critical section.
         */
        ~NodeHandle() noexcept;

        // Held-node access.
        /**
         * @brief   Reports whether a detached node is held.
         *
         * @return  True when a node is held.
         */
        explicit operator bool() const noexcept;

        /**
         * @brief   Returns the held node's value.
         *
         * @note    A node must be held.
         *
         * @return  Mutable reference to the stored value.
         */
        T &value() noexcept;

        /**
         * @brief   Returns the held node's value.
         *
         * @note    A node must be held.
         *
         * @return  Const reference to the stored value.
         */
        const T &value() const noexcept;

      private:
        friend class LinkedList;

        Node *m_node;   ///< Detached node; null when empty.
    };

    /**
     * @brief   Mutable iterator over the list elements.
     *
     * @note    Traversal is in list order. The iterator refers to its list
     *          element until that element is erased or detached, or its node is
     *          freed; `end` is represented by a null node.
     */
    class Iterator {
      public:
        // Creation and dereference.
        /**
         * @brief   Creates an end iterator.
         */
        Iterator() noexcept;

        /**
         * @brief   Returns the current element.
         *
         * @note    The iterator must not be at the end.
         *
         * @return  Mutable reference to the current element.
         */
        T &operator*() const noexcept;

        /**
         * @brief   Returns a pointer to the current element.
         *
         * @note    The iterator must not be at the end.
         *
         * @return  Mutable pointer to the current element.
         */
        T *operator->() const noexcept;

        // Traversal and comparison.
        /**
         * @brief   Advances to the next element.
         *
         * @return  A reference to this iterator.
         */
        Iterator &operator++() noexcept;

        /**
         * @brief   Advances to the next element.
         *
         * @return  A copy of the iterator before the advance.
         */
        Iterator operator++(int) noexcept;

        /**
         * @brief       Compares two iterators.
         *
         * @param[in]   other   Iterator to compare with.
         *
         * @return      True when both refer to the same node.
         */
        bool operator==(Iterator other) const noexcept;

        /**
         * @brief       Compares two iterators.
         *
         * @param[in]   other   Iterator to compare with.
         *
         * @return      True when the iterators refer to different nodes.
         */
        bool operator!=(Iterator other) const noexcept;

      private:
        friend class LinkedList;

        Node *m_node;   ///< Current node; null at the end.
    };

    /**
     * @brief   Const iterator over the list elements.
     *
     * @note    Traversal is in list order. The iterator refers to its list
     *          element until that element is erased or detached, or its node is
     *          freed; `end` is represented by a null node.
     */
    class ConstIterator {
      public:
        // Creation and dereference.
        /**
         * @brief   Creates an end iterator.
         */
        ConstIterator() noexcept;

        /**
         * @brief   Returns the current element.
         *
         * @note    The iterator must not be at the end.
         *
         * @return  Const reference to the current element.
         */
        const T &operator*() const noexcept;

        /**
         * @brief   Returns a pointer to the current element.
         *
         * @note    The iterator must not be at the end.
         *
         * @return  Const pointer to the current element.
         */
        const T *operator->() const noexcept;

        // Traversal and comparison.
        /**
         * @brief   Advances to the next element.
         *
         * @return  A reference to this iterator.
         */
        ConstIterator &operator++() noexcept;

        /**
         * @brief   Advances to the next element.
         *
         * @return  A copy of the iterator before the advance.
         */
        ConstIterator operator++(int) noexcept;

        /**
         * @brief       Compares two iterators.
         *
         * @param[in]   other   Iterator to compare with.
         *
         * @return      True when both refer to the same node.
         */
        bool operator==(ConstIterator other) const noexcept;

        /**
         * @brief       Compares two iterators.
         *
         * @param[in]   other   Iterator to compare with.
         *
         * @return      True when the iterators refer to different nodes.
         */
        bool operator!=(ConstIterator other) const noexcept;

      private:
        friend class LinkedList;

        Node *m_node;   ///< Current node; null at the end.
    };

    // Lifetime.
    /**
     * @brief   Creates an empty list.
     */
    LinkedList() noexcept;
    LinkedList(const LinkedList &)            = delete;
    LinkedList &operator=(const LinkedList &) = delete;

    /**
     * @brief           Transfers all nodes and leaves the source empty.
     *
     * @param[in, out]  other   List to move from.
     */
    LinkedList(LinkedList &&other) noexcept;

    /**
     * @brief           Frees the current nodes, then transfers the source's
     *                  nodes.
     *
     * @note            Frees every node of this list; must run outside a
     *                  critical section. The source is left empty.
     *
     * @param[in, out]  other   List to move from.
     *
     * @return          A reference to this list.
     */
    LinkedList &operator=(LinkedList &&other) noexcept;

    /**
     * @brief   Frees every node when the list is destroyed.
     *
     * @note    Frees all nodes; must run outside a critical section.
     */
    ~LinkedList() noexcept;

    // Size and ends.
    /**
     * @brief   Reports whether the list has no elements.
     *
     * @return  True when the list is empty.
     */
    [[nodiscard]] bool empty() const noexcept;

    /**
     * @brief   Returns the element count.
     *
     * @return  Number of linked elements.
     */
    [[nodiscard]] base::types::U32 size() const noexcept;

    /**
     * @brief   Returns the first element.
     *
     * @return  Mutable pointer to the first element, or null when empty.
     */
    T *front() noexcept;

    /**
     * @brief   Returns the first element.
     *
     * @return  Const pointer to the first element, or null when empty.
     */
    const T *front() const noexcept;

    /**
     * @brief   Returns the last element.
     *
     * @return  Mutable pointer to the last element, or null when empty.
     */
    T *back() noexcept;

    /**
     * @brief   Returns the last element.
     *
     * @return  Const pointer to the last element, or null when empty.
     */
    const T *back() const noexcept;

    // Iteration.
    /**
     * @brief   Returns the first mutable iterator.
     *
     * @return  Iterator to the first element, or `end()` when empty.
     */
    Iterator begin() noexcept;

    /**
     * @brief   Returns the past-the-end mutable iterator.
     *
     * @return  End iterator.
     */
    Iterator end() noexcept;

    /**
     * @brief   Returns the const first iterator.
     *
     * @return  Const iterator to the first element, or `end()` when empty.
     */
    ConstIterator begin() const noexcept;

    /**
     * @brief   Returns the const past-the-end iterator.
     *
     * @return  Const end iterator.
     */
    ConstIterator end() const noexcept;

    // Node insertion.
    /**
     * @brief       Allocates one detached node holding `value`.
     *
     * @note        Allocates one node through the `base` heap; must run outside
     *              a critical section.
     *
     * @param[in]   value   Value stored in the new node.
     *
     * @return      Handle owning the detached node.
     */
    static NodeHandle create_node(T value) noexcept;

    /**
     * @brief       Allocates one node and appends it.
     *
     * @note        Allocates one node through the `base` heap; must run outside
     *              a critical section.
     *
     * @param[in]   value   Value stored in the new node.
     */
    void push_back(T value) noexcept;

    /**
     * @brief       Allocates one node and prepends it.
     *
     * @note        Allocates one node through the `base` heap; must run outside
     *              a critical section.
     *
     * @param[in]   value   Value stored in the new node.
     */
    void push_front(T value) noexcept;

    /**
     * @brief           Appends one detached node and clears its handle.
     *
     * @note            Never allocates or releases. `node` must hold a detached
     *                  node; it becomes empty.
     *
     * @param[in, out]  node    Detached node to link at the tail.
     */
    void attach_back(NodeHandle &&node) noexcept;

    /**
     * @brief           Prepends one detached node and clears its handle.
     *
     * @note            Never allocates or releases. `node` must hold a detached
     *                  node; it becomes empty.
     *
     * @param[in, out]  node    Detached node to link at the head.
     */
    void attach_front(NodeHandle &&node) noexcept;

    /**
     * @brief           Inserts one detached node before `position`.
     *
     * @note            Never allocates or releases. `position` must be an
     *                  iterator of this list, including `end()`; `node` must
     *                  hold a detached node and becomes empty.
     *
     * @param[in]       position    Iterator before which to insert; `end()`
     *                              appends.
     * @param[in, out]  node        Detached node to link.
     *
     * @return          Iterator to the inserted element.
     */
    Iterator insert_before(Iterator position, NodeHandle &&node) noexcept;

    // Node removal.
    /**
     * @brief       Unlinks one node and frees it immediately.
     *
     * @note        Frees one node; must run outside a critical section.
     *              `position` must not be `end()`.
     *
     * @param[in]   position    Iterator to the element to erase.
     *
     * @return      Iterator following the erased element, or `end()`.
     */
    Iterator erase(Iterator position) noexcept;

    /**
     * @brief       Unlinks one node without freeing it.
     *
     * @note        Never allocates or releases. `position` must not be `end()`;
     *              the returned handle owns the node.
     *
     * @param[in]   position    Iterator to the element to detach.
     *
     * @return      Handle owning the detached node.
     */
    NodeHandle detach(Iterator position) noexcept;

    // List clearing.
    /**
     * @brief   Unlinks and frees every node.
     *
     * @note    Frees all nodes; must run outside a critical section. The list
     *          becomes empty.
     */
    void clear() noexcept;

  private:
    struct Node {
        // Payload.
        T value;    ///< Stored element.

        // Links.
        Node *previous; ///< Previous node; null at the head.
        Node *next;     ///< Next node; null at the tail.
    };

    // List bounds and size.
    Node            *m_head;    ///< First node; null when empty.
    Node            *m_tail;    ///< Last node; null when empty.
    base::types::U32 m_size;    ///< Linked node count.
};

} // namespace base::collection

#include <base/collection/linked_list.hpp>
