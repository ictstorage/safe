#ifndef NORMAL_LIST_HH
#define NORMAL_LIST_HH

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
        if (!head) return T();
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
        if (!tail) return T();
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
        if (tail) {
            tail->next = newNode;
        } else {
            head = newNode;
        }
        tail = newNode;
    }

    void remove(LinkedListNode<T>* node) {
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
        delete node;
    }

    // Search for a value in the list
    // And remove it if found
    void remove(T value) {
        LinkedListNode<T>* current = head;
        while (current && current->data != value) {
            current = current->next;
        }
        if (!current) return;
        if (current->prev) {
            current->prev->next = current->next;
        } else {
            head = current->next;
        }
        if (current->next) {
            current->next->prev = current->prev;
        } else {
            tail = current->prev;
        }
        delete current;
    }

    bool search(T value) {
        LinkedListNode<T>* current = head;
        while (current) {
            if (current->data == value) return true;
            current = current->next;
        }
        return false;
    }
};

} // namespace common

#endif // NORMAL_LIST_HH
