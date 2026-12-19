/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Change Logs:
 * Date           Author       Notes
 * 2020-12-04     tyx          first implementation
 */

#include "cpu_usage.h"

#ifndef CPU_USAGE_PERIOD_TICK
#define CPU_USAGE_PERIOD_TICK RT_TICK_PER_SECOND
#endif

cpu_usage_t *cpu_usage_obj(void)
{
    static struct cpu_usage _usage;
    return &_usage;
}

#if defined(AIC_CHIP_D13X) && defined(RT_USING_FINSH) && !defined(RT_USING_SMP)
#include <rthw.h>
#define CPUSTAT_THREADS 16

/* Only the shell takes a thread snapshot. Never dereference a saved TCB
 * after unlocking the scheduler: a thread can exit during the sample. */
static struct
{
    rt_bool_t in_use;
    volatile unsigned remaining;
    unsigned count;
    struct
    {
        rt_ubase_t id;
        unsigned ticks;
        char name[RT_NAME_MAX + 1];
    } rows[CPUSTAT_THREADS];
} cpu_stats;

static void cpustat_sample(rt_thread_t current, rt_thread_t idle)
{
    unsigned i;
    --cpu_stats.remaining;
    if (current == idle)
    {
        ++cpu_stats.rows[0].ticks;
        return;
    }
    for (i = 1; i < cpu_stats.count; ++i)
    {
        if (cpu_stats.rows[i].id == (rt_ubase_t)current &&
            rt_strncmp(cpu_stats.rows[i].name, current->name, RT_NAME_MAX) == 0)
        {
            ++cpu_stats.rows[i].ticks;
            break;
        }
    }
}

static void cpustat_row(const char *name, unsigned ticks, unsigned total)
{
    unsigned tenths = (ticks * 1000U + total / 2) / total;
    rt_kprintf("%-16s %6u %3u.%u%%\n", name, ticks, tenths / 10, tenths % 10);
}

static int cpustat(int argc, char **argv)
{
    rt_object_t threads[CPUSTAT_THREADS];
    cpu_usage_t *obj = cpu_usage_obj();
    unsigned seconds = 5, total, other, i, count;
    rt_base_t level;

    if (argc == 2)
    {
        const char *p = argv[1];
        seconds = 0;
        while (*p >= '0' && *p <= '9' && seconds <= 60)
            seconds = seconds * 10 + (*p++ - '0');
        if (*p || seconds > 60)
            seconds = 0;
    }
    if (!seconds || argc > 2)
    {
        rt_kprintf("Usage: cpustat [seconds 1-60], default 5\n");
        return -1;
    }

    rt_enter_critical();
    if (cpu_stats.in_use || obj->state != CPU_USAGE_STATE_ACTIVATED || !obj->idle_stat[0].tid)
    {
        rt_exit_critical();
        rt_kprintf("cpustat busy or CPU sampling unavailable\n");
        return -1;
    }
    cpu_stats.in_use = RT_TRUE;
    /* Reserve row zero for idle even if the thread list exceeds our limit. */
    cpu_stats.count = 1;
    cpu_stats.rows[0].ticks = 0;
    rt_memcpy(cpu_stats.rows[0].name, obj->idle_stat[0].tid->name, RT_NAME_MAX);
    count = rt_object_get_pointers(RT_Object_Class_Thread, threads, CPUSTAT_THREADS);
    for (i = 0; i < count && cpu_stats.count < CPUSTAT_THREADS; ++i)
    {
        unsigned row;
        if ((rt_thread_t)threads[i] == obj->idle_stat[0].tid)
            continue;
        row = cpu_stats.count++;
        cpu_stats.rows[row].id = (rt_ubase_t)threads[i];
        cpu_stats.rows[row].ticks = 0;
        rt_memcpy(cpu_stats.rows[row].name, threads[i]->name, RT_NAME_MAX);
    }
    rt_exit_critical();

    rt_kprintf("Sampling for %u s...\n", seconds);
    total = seconds * RT_TICK_PER_SECOND;
    level = rt_hw_interrupt_disable();
    cpu_stats.remaining = total;
    rt_hw_interrupt_enable(level);
    rt_thread_delay(total);
    level = rt_hw_interrupt_disable();
    total -= cpu_stats.remaining;
    cpu_stats.remaining = 0;
    rt_hw_interrupt_enable(level);

    if (total)
    {
        rt_kprintf("thread            ticks    CPU\n");
        other = total;
        for (i = 0; i < cpu_stats.count; ++i)
        {
            cpustat_row(cpu_stats.rows[i].name, cpu_stats.rows[i].ticks, total);
            other -= cpu_stats.rows[i].ticks;
        }
        if (other)
            cpustat_row("[other]", other, total);
        rt_kprintf("---------------- ------ ------\n");
        cpustat_row("busy", total - cpu_stats.rows[0].ticks, total);
        rt_kprintf("samples=%u\n", total);
    }
    else
        rt_kprintf("No CPU samples\n");
    cpu_stats.in_use = RT_FALSE;
    return total ? 0 : -1;
}
MSH_CMD_EXPORT(cpustat, Show per-thread CPU usage over 1 to 60 seconds);
#endif

static void timeout(void *param)
{
    cpu_usage_t *obj = param;

    if (obj->state == CPU_USAGE_STATE_ACTIVATED)
    {
        rt_thread_t current = rt_thread_self();
        if (++obj->period == CPU_USAGE_PERIOD_TICK)
        {
            obj->period = 0;
            obj->idle_stat[0].load = CPU_USAGE_PERIOD_TICK - 
                (obj->idle_stat[0].idle_tick - obj->idle_stat[0].last_tick);
            obj->idle_stat[0].last_tick = obj->idle_stat[0].idle_tick;
        }

        if (current == obj->idle_stat[0].tid)
        {
            obj->idle_stat[0].idle_tick++;
        }
#ifdef CPUSTAT_THREADS
        if (cpu_stats.remaining)
            cpustat_sample(current, obj->idle_stat[0].tid);
#endif
    }
}

int cpu_usage_init(void)
{
    cpu_usage_t *obj = cpu_usage_obj();
    rt_timer_t t = &obj->time;
    char idle_name[RT_NAME_MAX];
    int i;

    if (rt_object_get_type(&t->parent) != RT_Object_Class_Timer)
    {
        /* init time */
        rt_timer_init(t, "usage", timeout, obj, 1,
            RT_TIMER_FLAG_PERIODIC | RT_TIMER_FLAG_HARD_TIMER);
        /* set cpus */
        obj->cpus = sizeof(obj->idle_stat) / sizeof(obj->idle_stat[0]);
        /* get idle thread handle */
        for (i = 0; i < obj->cpus; i++)
        {
            rt_snprintf(idle_name, sizeof(idle_name), "tidle%d", i);
            obj->idle_stat[i].tid = rt_thread_find(idle_name);
        }
        /* set flags */
        obj->state = CPU_USAGE_STATE_ACTIVATED;
        /* start */
        rt_timer_start(t);
    }
    return 0;
}

void cpu_usage_deinit(void)
{
    cpu_usage_t *obj = cpu_usage_obj();
    rt_timer_t t = &obj->time;

    if (rt_object_get_type(&t->parent) == RT_Object_Class_Timer)
    {
        rt_timer_stop(t);
        rt_timer_detach(t);
        rt_memset(obj, 0, sizeof(*obj));
    }
}

void cpu_usage_suspend(void)
{
    cpu_usage_t *obj = cpu_usage_obj();
    rt_timer_t t = &obj->time;

    if (obj->state == CPU_USAGE_STATE_ACTIVATED)
    {
        rt_timer_stop(t);
        obj->state = CPU_USAGE_STATE_SUSPEND;
        obj->suspend_tick = rt_tick_get();
    }
}

void cpu_usage_resume(void)
{
    cpu_usage_t *obj = cpu_usage_obj();
    rt_timer_t t = &obj->time;
    rt_tick_t tick;
    int i;

    if (obj->state == CPU_USAGE_STATE_SUSPEND)
    {
        tick = rt_tick_get() - obj->suspend_tick;
        for (i = 0; i < obj->cpus; i++)
        {
            obj->idle_stat[i].idle_tick += tick;
        }
        obj->state = CPU_USAGE_STATE_ACTIVATED;
        rt_timer_start(t);
    }
}

float cpu_load_average(void)
{
    cpu_usage_t *obj = cpu_usage_obj();
    rt_tick_t usage = 0;
    float load = 0.0;
    int i;

    if (obj->state == CPU_USAGE_STATE_ACTIVATED)
    {
        for (i = 0; i < obj->cpus; i++)
        {
            usage += obj->idle_stat[i].load;
        }
        load = 100.0 * usage / (CPU_USAGE_PERIOD_TICK * obj->cpus);
    }
    return load;
}

#ifdef RT_USING_COMPONENTS_INIT
INIT_APP_EXPORT(cpu_usage_init);
#endif
