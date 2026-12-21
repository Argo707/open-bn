/*
 * Circular doubly linked lists with a sentinel at the head.
 */

#include "pfs.h"

void ListInsertAfter(list_t *pos, list_t *item)
{
	item->next = pos->next;
	item->prev = pos;
	item->next->prev = item;
	pos->next = item;
}

list_t *ListDelete(list_t *item)
{
	item->prev->next = item->next;
	item->next->prev = item->prev;
	return item;
}

void ListForEach(list_t *head, void (*func)(list_t *))
{
	list_t *item;

	for (item = head->next; item != head; item = item->next) {
		func(item);
	}
}
