#ifndef NORMAL_LIST_HH
#define NORMAL_LIST_HH

namespace common {


template <typename T>
class LinkedListNode {
public:
    T data;
    LinkedListNode<T>* next;
    LinkedListNode<T>* prev;

    LinkedListNode(T value) : data(value), next(nullptr), prev(nullptr) {}
};

template <typename T>
class LinkedList {
private:
    LinkedListNode<T>* head;

public:
    LinkedList() : head(nullptr) {}

    ~LinkedList() {
        LinkedListNode<T>* current = head;
        LinkedListNode<T>* nextNode;
        while (current != nullptr) {
            nextNode = current->next;
            delete current;
            current = nextNode;
        }
    }

    void insert(T value) {
        LinkedListNode<T>* newNode = new LinkedListNode<T>(value);
        newNode->next = head;
        if (head != nullptr) {
            head->prev = newNode;
        }
        head = newNode;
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