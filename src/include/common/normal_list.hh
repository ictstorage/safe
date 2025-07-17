#ifndef NORMAL_LIST_HH
#define NORMAL_LIST_HH

#include "common/debug_assert.hh"
namespace common {

template <typename T> class LinkedList; // forward declaration

template <typename T>
class LinkedListNode {
    friend class LinkedList<T>;

private:
    T data;
    LinkedListNode<T> *next;
    LinkedListNode<T> *prev;

public:
    LinkedListNode(T value) : data(value), next(nullptr), prev(nullptr) {}

    T get_data() {
        return data;
    }

    LinkedListNode<T> *get_next() {
        return next;
    }

    LinkedListNode<T> *get_prev() {
        return prev;
    }
};

template <typename T>
class LinkedList {
private:
    LinkedListNode<T>* head;
    LinkedListNode<T>* tail;

public:
    LinkedList() : head(nullptr), tail(nullptr) {}

    ~LinkedList() {
        LinkedListNode<T>* current = head;
        while (current) {
            LinkedListNode<T>* nextNode = current->next;
            delete current;
            current = nextNode;
        }
    }

    bool empty() {
        return head == nullptr;
    }

    LinkedListNode<T>* get_head() {
        return head;
    }

    LinkedListNode<T>* get_tail() {
        return tail;
    }

    T pop_front() {
        DEBUG_ASSERT(head != nullptr, "Cannot pop from an empty list");
        LinkedListNode<T>* node = head;
        T value = node->data;
        head = head->next;
        if (head) {
            head->prev = nullptr;
        } else {
            tail = nullptr;
        }
        delete node;
        return value;
    }

    T pop_back() {
        DEBUG_ASSERT(tail != nullptr, "Cannot pop from an empty list");
        LinkedListNode<T>* node = tail;
        T value = node->data;
        tail = tail->prev;
        if (tail) {
            tail->next = nullptr;
        } else {
            head = nullptr;
        }
        delete node;
        return value;
    }

    void insert_head(T value) {
        LinkedListNode<T>* newNode = new LinkedListNode<T>(value);
        newNode->next = head;
        newNode->prev = nullptr;
        if (head) {
            head->prev = newNode;
        } else {
            tail = newNode;
        }
        head = newNode;
    }

    void push_back(T value) {
        LinkedListNode<T>* newNode = new LinkedListNode<T>(value);
        newNode->prev = tail;
        newNode->next = nullptr;
        if (tail) {
            tail->next = newNode;
        } else {
            head = newNode;
        }
        tail = newNode;
    }

    void remove(LinkedListNode<T>* node) {
        DEBUG_ASSERT(node != nullptr, "Cannot remove a null node");
        if (!node) return;
        if (node->prev) {
            node->prev->next = node->next;
        } else {
            head = node->next;
        }
        if (node->next) {
            node->next->prev = node->prev;
        } else {
            tail = node->prev;
        }
        node->next = nullptr;
        node->prev = nullptr;
        node->data = 0;
        // Free the memory of the node
        // Note: This is not a good practice in production code, as it can lead to memory leaks if not handled properly.
        // In a real-world scenario, you would want to manage memory more carefully.
        delete node;
    }

    // Search for a value in the list
    // And remove it if found
    void find_and_remove(T value) {
        LinkedListNode<T>* current = head;
        while (current && current->data != value) {
            current = current->next;
        }
        remove(current);
    }

    bool search(T value) {
        LinkedListNode<T>* current = head;
        while (current) {
            if (current->data == value) return true;
            current = current->next;
        }
        return false;
    }

    void concat_list(LinkedList<T>& other) {
        if (other.empty()) return;
        if (this->empty()) {
            this->head = other.head;
            this->tail = other.tail;
        } else {
            this->tail->next = other.head;
            other.head->prev = this->tail;
            this->tail = other.tail;
        }
        other.head = nullptr;
        other.tail = nullptr; // Clear the other list
    }
};

} // namespace common

#endif // NORMAL_LIST_HH
