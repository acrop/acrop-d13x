/* Read-only snapshot of the two static RT-Thread heaps on the D133. */
#include <rtthread.h>

#if defined(RT_USING_MEMHEAP) && defined(RT_USING_FINSH)

static void show_heap(const char *name)
{
    struct rt_memheap *heap = (struct rt_memheap *)rt_object_find(name, RT_Object_Class_MemHeap);
    const rt_size_t header = RT_ALIGN(sizeof(struct rt_memheap_item), RT_ALIGN_SIZE);
    const struct rt_memheap_item *item;
    rt_ubase_t start, tail;
    rt_size_t available, total = 0, largest = 0, blocks = 0;

    if (!heap) {
        rt_kprintf("%s not found\n", name);
        return;
    }
    if (heap->locked || rt_sem_trytake(&heap->lock) != RT_EOK) {
        rt_kprintf("%s busy, retry memstat\n", name);
        return;
    }

    start = (rt_ubase_t)heap->start_addr;
    tail = start + heap->pool_size - header;
    available = heap->available_size;
    /* Match MEMITEM_SIZE in kernel/rt-thread/src/memheap.c. next_free
     * walks the free list, next marks the physical end of this block. */
    for (item = heap->free_header.next_free; item != &heap->free_header; item = item->next_free) {
        rt_ubase_t addr = (rt_ubase_t)item;
        rt_ubase_t next;
        rt_size_t size;

        /* Bound the walk even if the free list contains a cycle. */
        if (addr < start || addr > tail - header || addr % RT_ALIGN_SIZE ||
            blocks >= heap->pool_size / header || item->pool_ptr != heap ||
            item->magic != 0x1ea01ea0U)
            break;
        next = (rt_ubase_t)item->next;
        if (next <= addr + header || next > tail || next % RT_ALIGN_SIZE)
            break;
        size = next - addr - header;
        if (size > available - total)
            break;
        total += size;
        if (size > largest)
            largest = size;
        ++blocks;
    }
    rt_sem_release(&heap->lock);

    if (item != &heap->free_header || total != available) {
        rt_kprintf("%s inconsistent free list\n", name);
        return;
    }
    rt_kprintf("%s free=%u largest=%u blocks=%u\n", name,
               (unsigned)available, (unsigned)largest, (unsigned)blocks);
}

static void memstat(void)
{
    rt_kprintf("memstat (bytes)\n");
    show_heap("heap_sys");
    show_heap("heap_cma");
}
MSH_CMD_EXPORT(memstat, Show free bytes and largest contiguous free block);

#endif
