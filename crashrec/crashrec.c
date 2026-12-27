/*
 * 固まり・クラッシュの記録(調査用)。
 *  - クラッシュ: 致命的エラーの内容を RAM に残して再起動
 *  - 固まり   : 最低優先度スレッドと sysworkq が 8 秒動けなければ記録して再起動
 *  - 割り込みごと止まった場合: ハードウェアのウォッチドッグ(12 秒)が再起動
 * 再起動後、記録を 10 秒ごとにログへ出す。
 */
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/fatal.h>
#include <zephyr/linker/linker-defs.h>
#include <zephyr/logging/log.h>
#include <cmsis_core.h>
#include <soc.h>

LOG_MODULE_REGISTER(crashrec, LOG_LEVEL_INF);

#define MAGIC 0x43524331u
#define TESTED 0x5Au
#define HANG_MS 8000
#define WDT_MS 12000
#define NTRACE 10

enum kind { KIND_NONE, KIND_FATAL, KIND_HANG };

struct trace {
	char name[16];
	uint32_t n;
	uint32_t addr[NTRACE];
};

struct record {
	uint32_t magic;
	uint32_t boots_since;
	uint32_t kind;
	uint32_t selftest;
	uint32_t uptime_ms;
	uint32_t reason;
	uint32_t pc, lr, xpsr, cfsr, hfsr, bfar, mmfar;
	uint32_t alive_ms; /* 最後に正常を確認した時刻 */
	uint32_t probe_pending; /* 1 なら sysworkq が応答していなかった */
	struct trace cur, sysq, input;
};

static struct record rec __used __attribute__((section(".crashrec")));
static struct record last; /* 起動時に控えた前回の記録 */
static uint32_t reset_cause;
static bool not_retained;
static bool in_selftest;

static const struct device *const wdt = DEVICE_DT_GET(DT_NODELABEL(wdt0));
static int wdt_channel = -1;
static volatile int64_t last_feed;
static atomic_t probe_done;

/* スタック上の、コード領域を指していそうな値を拾う(簡易バックトレース) */
static void scan_stack(struct trace *t, const struct k_thread *th, uint32_t sp)
{
	uint32_t lo = th->stack_info.start;
	uint32_t hi = lo + th->stack_info.size;
	const char *name = k_thread_name_get((k_tid_t)th);

	strncpy(t->name, name ? name : "?", sizeof(t->name) - 1);
	t->n = 0;
	if (sp < lo || sp >= hi) {
		return;
	}
	for (uint32_t *p = (uint32_t *)(sp & ~3u); (uint32_t)p < hi && t->n < NTRACE; p++) {
		uint32_t v = *p;

		if ((v & 1u) && v >= (uint32_t)__text_region_start &&
		    v < (uint32_t)__text_region_end) {
			t->addr[t->n++] = v & ~1u;
		}
	}
}

static void scan_others(const struct k_thread *th, void *unused)
{
	const char *name = k_thread_name_get((k_tid_t)th);

	if (name && strcmp(name, "input") == 0) {
		scan_stack(&rec.input, th, th->callee_saved.psp);
	}
}

static void capture(uint32_t kind)
{
	struct k_thread *cur = k_current_get();

	rec.kind = kind;
	rec.magic = MAGIC;
	rec.boots_since = 0;
	rec.selftest = in_selftest;
	rec.uptime_ms = k_uptime_get_32();
	rec.probe_pending = !atomic_get(&probe_done);
	scan_stack(&rec.cur, cur, __get_PSP());
	if (cur != &k_sys_work_q.thread) {
		scan_stack(&rec.sysq, &k_sys_work_q.thread, k_sys_work_q.thread.callee_saved.psp);
	}
	k_thread_foreach_unlocked(scan_others, NULL);
}

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	(void)irq_lock();
	memset(&rec, 0, sizeof(rec));
	rec.reason = reason;
	rec.cfsr = SCB->CFSR;
	rec.hfsr = SCB->HFSR;
	rec.bfar = SCB->BFAR;
	rec.mmfar = SCB->MMFAR;
	if (esf) {
		rec.pc = esf->basic.pc;
		rec.lr = esf->basic.lr;
		rec.xpsr = esf->basic.xpsr;
	}
	capture(KIND_FATAL);
	sys_reboot(SYS_REBOOT_COLD);
	CODE_UNREACHABLE;
}

static void hang_check(struct k_timer *timer)
{
	if (k_uptime_get() - last_feed < HANG_MS) {
		return;
	}

	/* 割り込まれたスレッドの例外フレーム: [5]=LR [6]=PC [7]=xPSR */
	const uint32_t *f = (const uint32_t *)__get_PSP();
	uint32_t alive = rec.alive_ms;

	memset(&rec, 0, sizeof(rec));
	rec.alive_ms = alive;
	rec.lr = f[5];
	rec.pc = f[6];
	rec.xpsr = f[7];
	capture(KIND_HANG);
	sys_reboot(SYS_REBOOT_COLD);
}
K_TIMER_DEFINE(hang_timer, hang_check, NULL);

static void probe_cb(struct k_work *work) { atomic_set(&probe_done, 1); }
static K_WORK_DEFINE(probe_work, probe_cb);

static void feeder(void *a, void *b, void *c)
{
	while (true) {
		if (atomic_get(&probe_done)) {
			last_feed = k_uptime_get();
			rec.alive_ms = (uint32_t)last_feed;
			if (wdt_channel >= 0) {
				wdt_feed(wdt, wdt_channel);
			}
			atomic_set(&probe_done, 0);
			k_work_submit(&probe_work);
		}
		k_sleep(K_SECONDS(1));
	}
}
K_THREAD_STACK_DEFINE(feeder_stack, 768);
static struct k_thread feeder_thread;

static void log_trace(const char *label, const struct trace *t)
{
	if (t->name[0] == '\0') {
		return;
	}
	LOG_ERR("CRASHREC %s thread=%s n=%u", label, t->name, t->n);
	for (uint32_t i = 0; i < t->n && i < NTRACE; i += 5) {
		LOG_ERR("CRASHREC %s  %08x %08x %08x %08x %08x", label, t->addr[i], t->addr[i + 1],
			t->addr[i + 2], t->addr[i + 3], t->addr[i + 4]);
	}
}

static void report(struct k_work *work)
{
	if (not_retained) {
		LOG_ERR("CRASHREC self-test FAILED: record was not retained over reboot");
	} else if (last.magic != MAGIC || last.kind == KIND_NONE) {
		LOG_INF("CRASHREC active, no record yet (resetreas=0x%x)", reset_cause);
	} else {
		LOG_ERR("CRASHREC ==== %s%s (boots since: %u) resetreas=0x%x",
			last.kind == KIND_FATAL ? "FATAL" : "HANG", last.selftest ? " SELFTEST" : "",
			last.boots_since, reset_cause);
		LOG_ERR("CRASHREC uptime=%u ms alive=%u ms sysworkq_stuck=%u reason=%u",
			last.uptime_ms, last.alive_ms, last.probe_pending, last.reason);
		LOG_ERR("CRASHREC pc=%08x lr=%08x xpsr=%08x", last.pc, last.lr, last.xpsr);
		LOG_ERR("CRASHREC cfsr=%08x hfsr=%08x bfar=%08x mmfar=%08x", last.cfsr, last.hfsr,
			last.bfar, last.mmfar);
		log_trace("cur", &last.cur);
		log_trace("sysq", &last.sysq);
		log_trace("input", &last.input);
	}
	k_work_schedule(k_work_delayable_from_work(work), K_SECONDS(10));
}
static K_WORK_DELAYABLE_DEFINE(report_work, report);

/* 初回だけわざとエラーを起こし、記録が再起動をまたいで残ることを確認する */
static void __maybe_unused selftest(struct k_work *work)
{
	in_selftest = true;
	NRF_POWER->GPREGRET2 = TESTED;
	k_oops();
}
static K_WORK_DELAYABLE_DEFINE(selftest_work, selftest);


static int crashrec_init(void)
{
	uint32_t cause = 0;

	if (hwinfo_get_reset_cause(&cause) == 0) {
		reset_cause = cause;
		hwinfo_clear_reset_cause();
	}

	if (rec.magic == MAGIC) {
		rec.boots_since += (rec.kind != KIND_NONE && rec.uptime_ms) ? 1 : 0;
		last = rec;
		rec.alive_ms = 0;
	} else if (IS_ENABLED(CONFIG_LALAPAD_CRASHREC_SELFTEST) && NRF_POWER->GPREGRET2 == TESTED) {
		/* 自己テスト済みなのに記録が無い: 繰り返し再起動しないようにする */
		not_retained = true;
	} else {
		memset(&rec, 0, sizeof(rec));
		rec.magic = MAGIC;
		if (IS_ENABLED(CONFIG_LALAPAD_CRASHREC_SELFTEST)) {
			k_work_schedule(&selftest_work, K_SECONDS(30));
		}
	}

	if (device_is_ready(wdt)) {
		struct wdt_timeout_cfg cfg = {
			.window = {.min = 0, .max = WDT_MS},
			.flags = WDT_FLAG_RESET_SOC,
		};

		wdt_channel = wdt_install_timeout(wdt, &cfg);
		if (wdt_channel >= 0 && wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG) == 0) {
			wdt_feed(wdt, wdt_channel);
		}
	}

	last_feed = k_uptime_get();
	atomic_set(&probe_done, 1);
	k_thread_create(&feeder_thread, feeder_stack, K_THREAD_STACK_SIZEOF(feeder_stack), feeder,
			NULL, NULL, NULL, K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&feeder_thread, "crashrec");
	k_timer_start(&hang_timer, K_SECONDS(1), K_SECONDS(1));
	k_work_schedule(&report_work, K_SECONDS(8));
	return 0;
}
SYS_INIT(crashrec_init, APPLICATION, 99);
