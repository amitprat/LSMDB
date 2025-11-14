#!/usr/bin/env python3
"""
Enhanced counter log parser with UUID-based aggregation support.
Aggregates metrics across different UUIDs showing counts, bytes, and average latencies.
"""
import sys
from collections import defaultdict
from dataclasses import dataclass
from typing import Dict, Tuple, List, Optional, Set

@dataclass
class Agg:
    counter: int = 0
    gauge: int = 0
    timer_count: int = 0
    timer_total_ns: int = 0
    last_ts: int = 0
    uuid_count: int = 0  # Number of unique UUIDs seen
    uuids: Set[str] = None  # Track unique UUIDs

    def __post_init__(self):
        if self.uuids is None:
            self.uuids = set()

# Component ID to name mapping (common LSM components)
COMPONENT_NAMES = {
    0: "System",
    3: "BloomFilter",
    10: "HotKeyCache",
    11: "BlockCache",
    20: "FileSystem",
    30: "WAL",
    40: "LSM",
}

# Metric categories for better organization
METRIC_CATEGORIES = {
    "bloom": ("Bloom Filters", "🌸"),
    "cache": ("Cache Layer", "💾"),
    "wal": ("Write-Ahead Log", "📝"),
    "lsm": ("LSM Engine", "🔧"),
    "memtable": ("MemTable", "📊"),
    "fs": ("File System", "💿"),
    "compaction": ("Compaction", "🔄"),
}

def parse_line(line: str) -> Optional[Dict[str, str]]:
    """Parse a single counters.log line into key-value pairs."""
    parts = line.strip().split()
    if not parts:
        return None
    kv: Dict[str, str] = {}
    for p in parts:
        if "=" not in p:
            continue
        k, v = p.split("=", 1)
        kv[k] = v
    return kv if kv else None

def update_agg(agg: Agg, kv: dict):
    """Accumulate a single metric sample into an Agg bucket."""
    agg.counter += int(kv.get("counter", "0"))
    agg.timer_count += int(kv.get("timer.count", "0"))
    agg.timer_total_ns += int(kv.get("timer.totalNs", "0"))
    agg.last_ts = int(kv.get("ts", "0"))

    # Track unique UUIDs
    uuid = kv.get("uuid", "")
    if uuid:
        if uuid not in agg.uuids:
            agg.uuids.add(uuid)
            agg.uuid_count = len(agg.uuids)

    # Gauges: keep last-seen value
    if "gauge" in kv:
        agg.gauge = int(kv["gauge"])

def format_bytes(v: int) -> str:
    """Format bytes in human-readable units."""
    if v == 0:
        return "0 B"
    absv = abs(v)
    if absv < 1024:
        return f"{v} B"
    kb = v / 1024.0
    if abs(kb) < 1024:
        return f"{kb:.1f} KB"
    mb = kb / 1024.0
    if abs(mb) < 1024:
        return f"{mb:.1f} MB"
    gb = mb / 1024.0
    if abs(gb) < 1024:
        return f"{gb:.2f} GB"
    tb = gb / 1024.0
    return f"{tb:.2f} TB"

def format_ns(ns: int) -> str:
    """Format nanoseconds in human-readable time units."""
    if ns == 0:
        return "0 s"
    if ns < 1000:
        return f"{ns} ns"
    us = ns / 1000.0
    if us < 1000:
        return f"{us:.1f} µs"
    ms = us / 1000.0
    if ms < 1000:
        return f"{ms:.2f} ms"
    s = ms / 1000.0
    return f"{s:.3f} s"

def format_number(n: int) -> str:
    """Format large numbers with thousand separators."""
    return f"{n:,}"

def is_byte_metric(name: str) -> bool:
    """Check if metric represents byte quantities."""
    return any(x in name for x in [".bytes", "memory.bytes", "approx_bytes"])

def is_count_metric(name: str) -> bool:
    """Check if metric represents counts/operations."""
    return any(x in name for x in [".count", ".hit", ".miss", ".insert", ".evict", "probe.positive", "probe.negative"])

def is_latency_metric(name: str) -> bool:
    """Check if metric represents latency/duration."""
    return "latency" in name or "duration" in name

def is_entries_metric(name: str) -> bool:
    """Check if metric represents entry counts."""
    return ".entries" in name or "size.entries" in name

def get_category(metric_name: str) -> Tuple[str, str]:
    """Get category and emoji for a metric."""
    for prefix, (name, emoji) in METRIC_CATEGORIES.items():
        if metric_name.startswith(f"{prefix}."):
            return name, emoji
    return "Other", "📌"

def format_metric_value(metric_name: str, agg: Agg, show_type: str = "auto") -> str:
    """Format metric value based on its type."""
    if show_type == "timer" or (agg.timer_count > 0 and show_type == "auto"):
        if agg.timer_count == 0:
            return "-"
        avg_ns = agg.timer_total_ns / agg.timer_count
        return f"{format_ns(int(avg_ns))} avg"

    # For gauges, use the gauge value; for counters, use counter value
    value = agg.gauge if agg.gauge > 0 else agg.counter

    if is_byte_metric(metric_name):
        return format_bytes(value)

    if is_entries_metric(metric_name):
        return f"{format_number(value)} entries"

    if is_count_metric(metric_name):
        return format_number(agg.counter)

    # Default: show gauge if present, otherwise counter
    if agg.gauge > 0:
        return format_number(agg.gauge)
    return format_number(agg.counter)

def load_aggregates(path: str):
    """Load and aggregate metrics from counters.log."""
    by_metric: Dict[str, Agg] = defaultdict(Agg)
    by_metric_comp: Dict[Tuple[str, int], Agg] = defaultdict(Agg)

    with open(path, "r") as f:
        for line in f:
            kv = parse_line(line)
            if not kv or "metric" not in kv:
                continue

            metric = kv["metric"]
            comp = int(kv.get("component", "0"))

            update_agg(by_metric[metric], kv)
            update_agg(by_metric_comp[(metric, comp)], kv)

    return by_metric, by_metric_comp

def print_section_header(title: str, emoji: str = ""):
    """Print a formatted section header."""
    header = f"{emoji} {title}" if emoji else title
    print(f"\n{'=' * 100}")
    print(f"  {header}")
    print('=' * 100)

def print_metrics_table(metrics: List[Tuple[str, Agg]], title: str = "Metrics"):
    """Print metrics in a nicely formatted table."""
    if not metrics:
        print("  (no data)")
        return

    # Calculate column widths
    max_name_len = max(len(name) for name, _ in metrics)
    max_name_len = min(max_name_len, 45)  # Cap at 45 chars

    # Header
    print(f"\n  {'Metric':<{max_name_len}}  {'Value':>20}  {'UUIDs':>8}  {'Details':>25}")
    print(f"  {'-' * max_name_len}  {'-' * 20}  {'-' * 8}  {'-' * 25}")

    # Rows
    for name, agg in metrics:
        short_name = name if len(name) <= max_name_len else name[:max_name_len-3] + "..."
        value = format_metric_value(name, agg)
        uuid_str = str(agg.uuid_count) if agg.uuid_count > 0 else "-"

        # Add details column
        details = []
        if agg.counter > 0 and not is_count_metric(name):
            details.append(f"cnt:{format_number(agg.counter)}")
        if agg.timer_count > 0:
            details.append(f"calls:{format_number(agg.timer_count)}")
            details.append(f"tot:{format_ns(agg.timer_total_ns)}")

        details_str = " ".join(details) if details else ""

        print(f"  {short_name:<{max_name_len}}  {value:>20}  {uuid_str:>8}  {details_str:>25}")

def print_summary(by_metric: Dict[str, Agg]):
    """Print high-level summary dashboard."""
    print("\n" + "=" * 100)
    print("  📊 LSM ENGINE METRICS SUMMARY")
    print("=" * 100)

    # Group metrics by category
    by_category: Dict[str, List[Tuple[str, Agg]]] = defaultdict(list)
    for metric, agg in by_metric.items():
        category, _ = get_category(metric)
        by_category[category].append((metric, agg))

    # Print each category
    for category_name, emoji in sorted(set((cat, METRIC_CATEGORIES.get(k.split('.')[0], ("Other", "📌"))[1])
                                           for k in by_metric.keys()
                                           for cat, _ in [get_category(k)])):
        if category_name in by_category:
            metrics = sorted(by_category[category_name])
            print_section_header(category_name, emoji)
            print_metrics_table(metrics)

def print_component_breakdown(by_metric_comp: Dict[Tuple[str, int], Agg]):
    """Print per-component breakdown for metrics that have multiple components."""
    print("\n" + "=" * 100)
    print("  🔍 PER-COMPONENT BREAKDOWN")
    print("=" * 100)

    # Group by metric
    by_metric: Dict[str, List[Tuple[int, Agg]]] = defaultdict(list)
    for (metric, comp), agg in by_metric_comp.items():
        by_metric[metric].append((comp, agg))

    # Only show metrics that have multiple components
    multi_comp = {k: v for k, v in by_metric.items() if len(v) > 1}

    if not multi_comp:
        print("  (no multi-component metrics)")
        return

    for metric in sorted(multi_comp.keys()):
        components = sorted(multi_comp[metric], key=lambda x: x[0])

        category, emoji = get_category(metric)
        print(f"\n{emoji} {metric}")
        print(f"  {'Component':<20}  {'Value':>20}  {'UUIDs':>8}  {'Details':>25}")
        print(f"  {'-' * 20}  {'-' * 20}  {'-' * 8}  {'-' * 25}")

        for comp_id, agg in components:
            comp_name = COMPONENT_NAMES.get(comp_id, f"Component_{comp_id}")
            value = format_metric_value(metric, agg)
            uuid_str = str(agg.uuid_count) if agg.uuid_count > 0 else "-"

            details = []
            if agg.counter > 0 and not is_count_metric(metric):
                details.append(f"cnt:{format_number(agg.counter)}")
            if agg.timer_count > 0:
                details.append(f"calls:{format_number(agg.timer_count)}")
                details.append(f"tot:{format_ns(agg.timer_total_ns)}")

            details_str = " ".join(details) if details else ""
            print(f"  {comp_name:<20}  {value:>20}  {uuid_str:>8}  {details_str:>25}")

def print_quick_stats(by_metric: Dict[str, Agg]):
    """Print quick statistics overview."""
    print("\n" + "=" * 100)
    print("  ⚡ QUICK STATS")
    print("=" * 100)

    stats = []

    # Operations
    puts = by_metric.get("lsm.write.put.count", Agg())
    dels = by_metric.get("lsm.write.del.count", Agg())
    gets = by_metric.get("lsm.read.get.count", Agg())
    scans = by_metric.get("lsm.read.scan.count", Agg())
    ranges = by_metric.get("lsm.read.range.count", Agg())

    if puts.counter + dels.counter > 0:
        stats.append(("Total Writes", format_number(puts.counter + dels.counter)))
    if gets.counter > 0:
        stats.append(("Total Reads (Get)", format_number(gets.counter)))
    if scans.counter > 0:
        stats.append(("Total Scans", format_number(scans.counter)))
    if ranges.counter > 0:
        stats.append(("Total Range Scans", format_number(ranges.counter)))

    # Cache performance
    cache_hit = by_metric.get("cache.block.hit", Agg())
    cache_miss = by_metric.get("cache.block.miss", Agg())
    total_cache = cache_hit.counter + cache_miss.counter
    if total_cache > 0:
        hit_rate = (cache_hit.counter / total_cache) * 100
        stats.append(("Cache Hit Rate", f"{hit_rate:.1f}%"))

    # Bloom filter
    bloom_pos = by_metric.get("bloom.probe.positive", Agg())
    bloom_neg = by_metric.get("bloom.probe.negative", Agg())
    bloom_total = bloom_pos.counter + bloom_neg.counter
    if bloom_total > 0:
        bloom_hit_rate = (bloom_pos.counter / bloom_total) * 100
        stats.append(("Bloom Hit Rate", f"{bloom_hit_rate:.1f}%"))

    # Latencies
    get_latency = by_metric.get("lsm.read.get.latency", Agg())
    if get_latency.timer_count > 0:
        avg = get_latency.timer_total_ns / get_latency.timer_count
        stats.append(("Avg Get Latency", format_ns(int(avg))))

    flush_latency = by_metric.get("lsm.flush.latency", Agg())
    if flush_latency.timer_count > 0:
        avg = flush_latency.timer_total_ns / flush_latency.timer_count
        stats.append(("Avg Flush Latency", format_ns(int(avg))))

    wal_latency = by_metric.get("wal.append.latency", Agg())
    if wal_latency.timer_count > 0:
        avg = wal_latency.timer_total_ns / wal_latency.timer_count
        stats.append(("Avg WAL Append Latency", format_ns(int(avg))))

    # Memory usage
    bloom_mem = by_metric.get("bloom.memory.bytes", Agg())
    if bloom_mem.gauge > 0:
        stats.append(("Bloom Memory", format_bytes(bloom_mem.gauge)))

    cache_mem = by_metric.get("cache.block.size.bytes", Agg())
    if cache_mem.gauge > 0:
        stats.append(("Cache Size", format_bytes(cache_mem.gauge)))

    hot_cache_mem = by_metric.get("cache.hot.key.size.bytes", Agg())
    if hot_cache_mem.counter > 0:
        stats.append(("Hot Key Cache Size", format_bytes(hot_cache_mem.counter)))

    # Flush stats
    flush_count = by_metric.get("lsm.flush.count", Agg())
    flush_bytes = by_metric.get("lsm.flush.bytes", Agg())
    if flush_count.counter > 0:
        stats.append(("Total Flushes", format_number(flush_count.counter)))
    if flush_bytes.counter > 0:
        stats.append(("Total Flushed Bytes", format_bytes(flush_bytes.counter)))

    # Print stats in two columns
    mid = (len(stats) + 1) // 2
    col1 = stats[:mid]
    col2 = stats[mid:]

    max_rows = max(len(col1), len(col2))
    for i in range(max_rows):
        left = f"  {col1[i][0]:<28}  {col1[i][1]:>18}" if i < len(col1) else " " * 50
        right = f"  {col2[i][0]:<28}  {col2[i][1]:>18}" if i < len(col2) else ""
        print(left + right)

def print_uuid_stats(by_metric: Dict[str, Agg]):
    """Print statistics about UUID usage."""
    print("\n" + "=" * 100)
    print("  🔑 UUID TRACKING STATS")
    print("=" * 100)

    metrics_with_uuids = [(name, agg) for name, agg in by_metric.items() if agg.uuid_count > 0]

    if not metrics_with_uuids:
        print("  No metrics with UUIDs tracked")
        return

    # Sort by UUID count
    metrics_with_uuids.sort(key=lambda x: x[1].uuid_count, reverse=True)

    print(f"\n  {'Metric':<50}  {'Unique UUIDs':>15}  {'Total Operations':>20}")
    print(f"  {'-' * 50}  {'-' * 15}  {'-' * 20}")

    for name, agg in metrics_with_uuids[:15]:  # Show top 15
        short_name = name if len(name) <= 50 else name[:47] + "..."
        ops = agg.counter if agg.counter > 0 else agg.timer_count
        print(f"  {short_name:<50}  {agg.uuid_count:>15,}  {ops:>20,}")

def main():
    if len(sys.argv) < 2:
        print("Usage: CounterAggregator.py <path-to-counters.log>", file=sys.stderr)
        print("\nDisplays LSM engine metrics in human-readable format with:")
        print("  - Quick stats overview")
        print("  - Metrics grouped by subsystem")
        print("  - Per-component breakdowns")
        print("  - UUID tracking and aggregation")
        sys.exit(1)

    path = sys.argv[1]

    try:
        by_metric, by_metric_comp = load_aggregates(path)
    except FileNotFoundError:
        print(f"Error: File not found: {path}", file=sys.stderr)
        sys.exit(1)
    except Exception as e:
        print(f"Error reading file: {e}", file=sys.stderr)
        sys.exit(1)

    if not by_metric:
        print("No metrics found in the log file.", file=sys.stderr)
        sys.exit(1)

    # Display reports
    print_quick_stats(by_metric)
    print_uuid_stats(by_metric)
    print_summary(by_metric)
    print_component_breakdown(by_metric_comp)

    print("\n" + "=" * 100)
    print(f"  📈 Total unique metrics: {len(by_metric)}")
    print("=" * 100 + "\n")

if __name__ == "__main__":
    main()