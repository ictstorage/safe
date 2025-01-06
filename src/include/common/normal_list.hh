#ifndef NORMAL_LIST_HH
#define NORMAL_LIST_HH

namespace common {

template <typename T>
class LinkedListNode {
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
        LinkedListNode<T>* nextNode;
        while (current != nullptr) {
            nextNode = current->next;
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

    T pop_front() {
        if (head == nullptr) {
            return T();
        }

        LinkedListNode<T>* node = head;
        T value = node->data;
        head = head->next;
        if (head != nullptr) {
            head->prev = nullptr;
        } else {
            tail = nullptr;
        }
        delete node;
        return value;
    }

    void insert_head(T value) {
        LinkedListNode<T>* newNode = new LinkedListNode<T>(value);
        newNode->next = head;
        if (head != nullptr) {
            head->prev = newNode;
        } else {
            tail = newNode;
        }
        head = newNode;
    }

    void push_back(T value) {
        LinkedListNode<T>* newNode = new LinkedListNode<T>(value);
        newNode->prev = tail;
        if (tail != nullptr) {
            tail->next = newNode;
        } else {
            head = newNode;
        }
        tail = newNode;
    }

    void remove(T value) {
        LinkedListNode<T>* current = head;

        while (current != nullptr && current->data != value) {
            current = current->next;
        }

        if (current == nullptr) return;

        if (current->prev != nullptr) {
            current->prev->next = current->next;
        } else {
            head = current->next;
        }

        if (current->next != nullptr) {
            current->next->prev = current->prev;
        } else {
            tail = current->prev;
        }

        delete current;
    }

    bool search(T value) {
        LinkedListNode<T>* current = head;
        while (current != nullptr) {
            if (current->data == value) {
                return true;
            }
            current = current->next;
        }
        return false;
    }
};

} // namespace common

#endif // NORMAL_LIST_HH