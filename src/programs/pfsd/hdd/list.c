/*
 * Circular doubly linked lists with a sentinel at the head.
 */

#include "hdd.h"

void hdd_ListInsertAfter(list_t *pos, list_t *item)
{
	item->next = pos->next;
	item->prev = pos;
	item->next->prev = item;
	pos->next = item;
}

list_t *hdd_ListDelete(list_t *item)
{
	item->prev->next = item->next;
	item->next->prev = item->prev;
	return item;
}

void hdd_ListForEach(list_t *head, void (*func)(list_t *))
{
	list_t *item;

	for (item = head->next; item != head; item = item->next) {
		func(item);
	}
}
