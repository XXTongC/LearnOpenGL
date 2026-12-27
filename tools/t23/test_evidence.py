import unittest
from evidence import latency, summarize, input_rows, check_resources, pair_changes


class AcceptanceTests(unittest.TestCase):
    def test_page_evidence(self):
        from evidence import managed_resources

        row = ("ResourceSummary cpuLive=0 cpuPeak=16777216 cpuSlots=2 pagesLive=0 "
               "uploadPeak=1024 pagesPeak=3 pageWait=1 pageWaitNs=100 "
               "retiring=0 retiringPeak=3 captureLive=0 capturePeak=6220800 pending=0")
        self.assertEqual(managed_resources(row, "C", 1024, 6220800)["pagesPeak"], 3)
        for bad in ("", row + "\n" + row, row.replace("cpuLive=0", "cpuLive=1"),
                    row.replace("pagesPeak=3", "pagesPeak=4"), row.replace("cpuSlots=2", "cpuSlots=1"),
                    row.replace("retiring=0", "retiring=1"), row.replace("6220800", "0"), row.replace("16777216", "16777217"),
                    row.replace("uploadPeak=1024", "uploadPeak=1025")):
            with self.assertRaises(ValueError):
                managed_resources(bad, "C", 1024, 6220800)

    def test_queue_delay_is_included(self):
        self.assertEqual(latency(1000000, 9000000, 11000000), (10, 2))
        for times in [(1, 0, 2), (3, 2, 5), (1, 4, 4)]:
            with self.assertRaises(ValueError):
                latency(*times)

    def test_first_corresponding_swap_and_real_time_only(self):
        log = (
            "T23Input id=2 seq=2 callback=1000000 sampled=9000000 raw=8300000 dt=0.0083 pause=0\n"
            "PresentedFrame id=2 swapNs=11000000\nPresentedFrame id=3 swapNs=12000000\n"
        )
        self.assertEqual(input_rows(log, 2)[0][-2:], (10, 2))
        for bad in (
            "",
            log.replace("seq=2", "seq=3"),
            log.replace("raw=8300000", "raw=0"),
            log.replace("id=2 swap", "id=1 swap"),
            log + log,
        ):
            with self.assertRaises(ValueError):
                input_rows(bad, 2)

    def test_nearest_rank_and_matched_changes(self):
        self.assertEqual(summarize(list(range(1, 601)))["p99"], 594)
        self.assertEqual(pair_changes([10, 50, 10, 50, 10, 50], [9] * 6), (-46, 6))
        with self.assertRaises(ValueError):
            pair_changes([10], [9])

    def test_input_gate_pairs_by_round_even_if_execution_order_reverses(self):
        from evidence import latency_delta

        # Median of paired differences is 3, difference of medians is 2.
        samples = []
        for i, (b, c) in enumerate(zip([2, 2, 2, 4, 4, 4], [5, 5, 5, 7, 7, 3]), 1):
            pair = [dict(round=i, variant="B", callbackP95=b), dict(round=i, variant="C", callbackP95=c)]
            samples.extend(pair if i % 2 else reversed(pair))
        self.assertEqual(latency_delta(samples), (3, 1))
        with self.assertRaises(ValueError):
            latency_delta(samples[:-1] + samples[:1])

    def test_individual_limits_not_only_total(self):
        mib = 1 << 20
        self.assertEqual(check_resources(16 * mib, 16 * mib, 32 * mib, 2, 0), [])
        self.assertEqual(len(check_resources(16 * mib + 1, 16 * mib + 1, 32 * mib + 1, 3, 1)), 5)


if __name__ == "__main__":
    unittest.main()
