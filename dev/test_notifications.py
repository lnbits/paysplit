"""Exercise the built PaySplit component with mocked LNbits host services.

Run after dev/build.sh using the LNbits Python environment:
    python -m unittest discover -s dev -p 'test_*.py'
"""

import json
import unittest
from itertools import combinations
from pathlib import Path

from wasmtime import Config, Engine, Store, WasiConfig, component

ROOT = Path(__file__).resolve().parents[1]


def record(**fields):
    value = component.Record()
    for name, field in fields.items():
        setattr(value, name.replace("_", "-"), field)
    return value


class PaymentNotificationsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        config = Config()
        config.wasm_component_model = True
        cls.engine = Engine(config)
        cls.module = component.Component.from_file(
            cls.engine, str(ROOT / "wasm/module.wasm")
        )

    def setUp(self):
        self.source = {
            "id": "wallet-1",
            "enabled": True,
            "max_amount": 0,
            "notification_channels": ["nostr", "telegram"],
        }
        self.targets = [
            {
                "id": "alice",
                "alias": "Alice",
                "lnurl": "alice@example.com",
                "percent": 50,
            },
            {"id": "bob", "alias": "", "lnurl": "bob@example.com", "percent": 30},
            {
                "id": "charlie",
                "alias": "Charlie",
                "lnurl": "charlie@example.com",
                "percent": 20,
            },
        ]
        self.outcomes = ["success", "pending", "fail"]
        self.calls = []
        self.notifications = []
        self.splits = []
        self.payments = []
        self.queued = True

        self.claims = {}
        self.tx = None
        self.commit_ok = True
        self.dispatch_error = False
        self.refresh_hash = "payment-hash"
        self.refresh_status = "success"
        self.refresh_msat = 300000
        self.reserves = []
        self.minimum = 0
        self.percent = 0
        self.invoices = {}
        self.jobs = []
        self.history = []
        self.invoice_error = False
        self.drop_result = False
        self.prepare_failure = False
        self.wrong_amount = False
        self.lost_commit = False
        self.lost_result = False

    def start(self, store):
        self.assertIsNone(self.tx)
        self.tx = "tx"
        return record(tx_id=self.tx)

    def finish(self, store, request):
        self.assertEqual(self.tx, getattr(request, "tx-id"))
        self.tx = None
        if self.lost_commit and any(s["status"] == "reserved" for s in self.splits):
            return record(ok=False)
        return record(ok=self.commit_ok)

    def storage_get(self, store, request):
        self.assertEqual(getattr(request, "tx-id"), self.tx)
        if request.table == "claims":
            item = self.claims.get(request.id)
        elif request.table == "targets":
            item = next(
                (
                    dict(t, source_wallet_id="wallet-1")
                    for t in self.targets
                    if t["id"] == request.id
                ),
                None,
            )
        elif request.table == "splits":
            item = next((s for s in self.splits if s["id"] == request.id), None)
        else:
            self.assertEqual(request.table, "sources")
            self.assertEqual(request.id, "wallet-1")
            item = self.source
        return record(data_json=json.dumps(item) if item else None)

    def storage_get_paginated(self, store, request):
        self.assertEqual(getattr(request, "tx-id"), self.tx)
        if request.table == "targets":
            rows = self.targets
        else:
            self.assertEqual(request.table, "splits")
            filters = json.loads(getattr(request, "filters-json"))
            rows = [
                s for s in self.splits if all(s.get(k) == v for k, v in filters.items())
            ]
        return record(rows_json=json.dumps(rows, ensure_ascii=False), total=len(rows))

    def storage_set(self, store, request):
        self.assertEqual(getattr(request, "tx-id"), self.tx)
        row = json.loads(getattr(request, "data-json"))
        if request.table == "sources":
            self.source = row
        elif request.table == "claims":
            self.assertEqual(self.tx, "tx")
            self.assertEqual(list(row), ["id"])
            self.assertNotIn(row["id"], self.claims)
            self.claims[row["id"]] = row
        elif request.table == "targets":
            self.targets.append(row)
        else:
            self.assertEqual(request.table, "splits")
            if row["status"] in ("unsent", "queued", "reserved"):
                self.assertEqual(self.tx, "tx")
                if row["status"] == "reserved":
                    self.assertTrue(row["target_payment_hash"])
                    self.calls.append("reserve")
            else:
                self.assertIsNone(self.tx)
                self.calls.append("save")
                if self.lost_result:
                    return record(ok=False)
            self.splits = [s for s in self.splits if s["id"] != row["id"]]
            self.splits.append(row)
        return record(ok=True)

    def refresh(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        return record(
            checking_id="checking-id",
            payment_hash=self.refresh_hash,
            status=self.refresh_status,
            amount_msat=self.refresh_msat,
            pending=self.refresh_status == "pending",
            success=self.refresh_status == "success",
        )

    def fee_reserve(self, store, request):
        msat = getattr(request, "amount-msat")
        self.reserves.append(msat)
        return record(fee_reserve_msat=max(self.minimum, msat * self.percent // 100))

    def schedule(self, store, request):
        self.assertIsNone(self.tx)
        self.assertEqual(request.scope, "user")
        self.assertEqual(request.handler, "resume-queued")
        self.assertEqual(getattr(request, "cron-expression"), "* * * * *")
        self.assertEqual(self.jobs, [])
        self.jobs.append({"id": "job", "handler": request.handler, "enabled": True})
        return record(schedule_json=json.dumps(self.jobs[0]))

    def list_payments(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        self.assertEqual(request.direction, "outgoing")
        self.assertEqual(request.tag, "paysplit")
        return record(items=self.history, next_cursor=None)

    def decode(self, store, request):
        destination, sats = self.invoices[request.bolt11]
        return record(
            valid=True,
            payment_hash="internal" if destination == "wallet-2" else "payment-hash",
            amount_msat=sats * 1000 + self.wrong_amount,
        )

    def invoice(self, store, request):
        self.assertIsNone(self.tx)
        split = next(s for s in self.splits if s["id"] == getattr(request, "source-id"))
        self.assertEqual(split["recipient_wallet"], "wallet-2")
        self.assertEqual(split["status"], "unsent")
        self.assertEqual(split["amount_sat"], request.amount)
        if self.invoice_error:
            raise RuntimeError("Interrupted invoice creation")
        self.invoices["ln-test"] = ("wallet-2", int(request.amount))
        return record(payment_hash="internal", payment_request="ln-test")

    def pay_invoice(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        self.assertIsNone(self.tx)
        self.assertTrue(self.claims)
        transfer = self.splits[-1]
        self.assertEqual(transfer["status"], "reserved")
        self.assertEqual(request.description, "PaySplit transfer " + transfer["id"])
        destination, amount = self.invoices[getattr(request, "payment-request")]
        self.assertEqual(getattr(request, "max-sat"), amount)
        self.assertEqual(transfer["amount_sat"], amount)
        if self.dispatch_error:
            raise RuntimeError("Simulated lost payment response")
        outcome = self.outcomes[len(self.payments)]
        self.calls.append("pay")
        self.payments.append((destination, amount))
        if self.drop_result:
            raise RuntimeError("Interrupted after spending")
        return record(
            ok=outcome not in ("fail", "denied"),
            error="Payment failed" if outcome == "fail" else None,
            checking_id=None if outcome == "denied" else "checking-id",
            payment_hash=(
                None if outcome == "denied" else transfer["target_payment_hash"]
            ),
            status=None if outcome == "denied" else outcome,
            amount_msat=0 if outcome == "denied" else amount * 1000,
            fee_msat=0,
            pending=outcome == "pending",
            success=outcome == "success",
            payment_request=None,
        )

    def pay_lnurl(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        self.assertIsNone(self.tx)
        self.assertTrue(getattr(request, "fetch-only"))
        if self.invoice_error:
            raise RuntimeError("Interrupted invoice creation")
        self.invoices["ln-external"] = (request.lnurl, int(request.amount))
        return record(
            ok=not self.prepare_failure,
            error=None,
            checking_id=None,
            payment_hash=None,
            status=None,
            amount_msat=0,
            fee_msat=0,
            pending=False,
            success=False,
            payment_request=None if self.prepare_failure else "ln-external",
        )

    def notify(self, store, request):
        self.assertEqual(set(vars(request)), {"type", "message"})
        self.assertTrue(request.message.strip())
        self.assertLessEqual(len(request.message), 4096)
        self.calls.append(request.type)
        self.notifications.append((request.type, request.message))
        return record(queued=self.queued)

    def call_export(self, export_name, payload):
        store = Store(self.engine)
        store.set_wasi(WasiConfig())
        linker = component.Linker(self.engine)
        linker.add_wasip2()
        with linker.root() as root:
            with root.add_instance("lnbits:extension/utils") as utils:
                utils.add_func("fee-reserve", self.fee_reserve)
            with root.add_instance("lnbits:extension/utils-lightning") as lightning:
                lightning.add_func("decode-invoice", self.decode)
            with root.add_instance("lnbits:extension/scheduler") as scheduler:
                scheduler.add_func("set-schedule", self.schedule)
                scheduler.add_func(
                    "list-schedules",
                    lambda store, req: record(schedules_json=json.dumps(self.jobs)),
                )
            with root.add_instance("lnbits:extension/host") as host:
                for name, handler in {
                    "storage-start-transaction": self.start,
                    "storage-commit-transaction": self.finish,
                    "storage-rollback-transaction": self.finish,
                    "refresh-payment": self.refresh,
                    "list-payments": self.list_payments,
                    "create-invoice-public": self.invoice,
                    "pay-invoice": self.pay_invoice,
                    "storage-get": self.storage_get,
                    "storage-set": self.storage_set,
                    "storage-get-paginated": self.storage_get_paginated,
                    "storage-delete": lambda store, request: record(ok=True),
                    "pay-lnurl": self.pay_lnurl,
                    "list-user-wallets": lambda store: record(
                        wallets=[
                            record(
                                id=w,
                                name=w,
                                currency=None,
                                wallet_type="lightning",
                                receiving_ready=True,
                            )
                            for w in ["wallet-1", "wallet-2"]
                        ]
                    ),
                    "random-id": lambda store, request: record(
                        id=f"split-{len(self.splits)}"
                    ),
                    "now": lambda store: record(timestamp=1000),
                    "log": lambda store, request: record(ok=True),
                    "notifications-send-user-notification": self.notify,
                }.items():
                    host.add_func(name, handler)
        instance = linker.instantiate(store, self.module)
        function = instance.get_func(store, export_name)
        result = function(store, json.dumps(payload, ensure_ascii=False))
        function.post_return(store)
        return json.loads(result)

    def invoke(self, **event_fields):
        event = {
            "walletId": "wallet-1",
            "paymentHash": "incoming-hash",
            "status": "success",
            "pending": False,
            "amountMsat": 1000000,
        }
        event.update(event_fields)
        return self.call_export("record-payment", event)

    def test_only_selected_channels_receive_notifications(self):
        channels = ("email", "nostr", "telegram")
        for count in range(4):
            for selected in combinations(channels, count):
                with self.subTest(selected=selected):
                    self.setUp()
                    self.source["notification_channels"] = list(selected)
                    result = self.invoke()
                    self.assertEqual(
                        [kind for kind, _ in self.notifications], list(selected)
                    )
                    self.assertEqual(
                        self.calls, ["reserve", "pay", "save"] * 3 + list(selected)
                    )
                    self.assertEqual(len(self.payments), 3)
                    self.assertEqual(
                        result,
                        {"ok": True, "data": {"sent": 1, "failed": 1, "pending": 1}},
                    )

    def test_missing_channels_default_to_no_notifications(self):
        del self.source["notification_channels"]
        self.assertTrue(self.invoke()["ok"])
        self.assertEqual(self.notifications, [])
        self.assertEqual(len(self.payments), 3)

    def test_duplicate_and_unknown_channels_do_not_add_notifications(self):
        self.source["notification_channels"] = ["email", "email", "sms", "mail"]
        self.invoke()
        self.assertEqual([kind for kind, _ in self.notifications], ["email"])

    def test_save_and_reload_notification_channels_then_clear_them(self):
        self.targets = []
        for channels in (["email", "nostr", "telegram"], ["telegram"], []):
            with self.subTest(channels=channels):
                saved = self.call_export(
                    "save-source",
                    {
                        "walletId": "wallet-1",
                        "enabled": True,
                        "targets": [],
                        "notificationChannels": channels,
                    },
                )
                self.assertTrue(saved["ok"])
                self.assertEqual(
                    saved["data"]["source"]["notification_channels"], channels
                )
                loaded = self.call_export("get-source", {"walletId": "wallet-1"})
                self.assertEqual(
                    loaded["data"]["source"]["notification_channels"], channels
                )
                self.notifications = []
                self.invoke(paymentHash=f"hash-{len(channels)}")
                self.assertEqual([kind for kind, _ in self.notifications], channels)

    def test_saving_without_notification_channels_defaults_to_none(self):
        self.targets = []
        saved = self.call_export(
            "save-source",
            {
                "walletId": "wallet-1",
                "targets": [],
            },
        )
        self.assertTrue(saved["ok"])
        self.assertEqual(saved["data"]["source"]["notification_channels"], [])
        self.invoke()
        self.assertEqual(self.notifications, [])

    def test_summary_sent_to_both_channels_after_all_splits(self):
        result = self.invoke()
        message = (
            "Received amount: 1000 sats\n"
            "Split 1: Alice 500 sats. success\n"
            "Split 2: bob@example.com 300 sats. pending\n"
            "Split 3: Charlie 200 sats. fail"
        )
        self.assertEqual(
            self.notifications, [("nostr", message), ("telegram", message)]
        )
        self.assertEqual(
            self.calls, ["reserve", "pay", "save"] * 3 + ["nostr", "telegram"]
        )
        self.assertEqual(
            self.payments,
            [
                ("alice@example.com", 500),
                ("bob@example.com", 300),
                ("charlie@example.com", 200),
            ],
        )
        self.assertEqual(
            [split["status"] for split in self.splits], ["success", "pending", "failed"]
        )
        self.assertEqual(
            result, {"ok": True, "data": {"sent": 1, "failed": 1, "pending": 1}}
        )

    def test_skipped_events_do_not_notify_or_pay(self):
        for event in (
            {"amountMsat": 0},
            {"splitted": True},
            {"background_payment": True},
            {"walletId": ""},
        ):
            with self.subTest(event=event):
                self.assertIn("skipped", self.invoke(**event)["data"])
        self.assertEqual(self.calls, [])

    def test_disabled_missing_or_over_limit_sources_do_not_notify(self):
        for source in (None, {"enabled": False}, {"enabled": True, "max_amount": 500}):
            with self.subTest(source=source):
                self.source = source
                self.assertIn("skipped", self.invoke()["data"])
        self.assertEqual(self.calls, [])

    def test_rounding_and_zero_amount_targets(self):
        self.targets[0]["percent"] = 0.01
        self.targets[1]["percent"] = 50
        self.targets[2]["percent"] = 49.99
        self.outcomes = ["success", "pending"]
        self.invoke(amountMsat=3500)
        message = (
            "Received amount: 3 sats\n"
            "Split 1: bob@example.com 1 sats. success\n"
            "Split 2: Charlie 1 sats. pending"
        )
        self.assertEqual(
            self.notifications, [("nostr", message), ("telegram", message)]
        )

    def test_unicode_alias(self):
        self.targets[0]["alias"] = "Ștefan ⚡"
        self.invoke()
        self.assertIn("Split 1: Ștefan ⚡ 500 sats. success", self.notifications[0][1])

    def test_telegram_escapes_aliases_and_lnurls(self):
        self.source["notification_channels"] = ["email", "nostr", "telegram"]
        self.targets[0]["alias"] = "Alice_[team]*`"
        self.targets[1]["lnurl"] = "bob_smith@example.com"
        self.invoke()
        email, nostr, telegram = [message for _, message in self.notifications]
        self.assertEqual(email, nostr)
        self.assertIn("Alice_[team]*`", nostr)
        self.assertIn(r"Alice\_\[team]\*\`", telegram)
        self.assertIn("bob_smith@example.com", nostr)
        self.assertIn(r"bob\_smith@example.com", telegram)

    def test_long_summaries_preserve_every_split(self):
        self.source["notification_channels"] = ["email", "nostr", "telegram"]
        self.targets = [
            {
                "id": str(i),
                "alias": f"Target {i} " + "⚡" * 30,
                "lnurl": f"{i}@example.com",
                "percent": 1,
            }
            for i in range(100)
        ]
        self.outcomes = ["pending"] * len(self.targets)
        self.assertEqual(self.invoke()["data"]["unsent"], 90)
        self.assertEqual(len(self.payments), 10)
        self.assertEqual(len(self.splits), 100)
        self.assertEqual(sum(row["status"] == "unsent" for row in self.splits), 90)
        expected = "Received amount: 1000 sats" + "".join(
            f"\nSplit {i + 1}: {target['alias']} 10 sats. {'pending' if i < 10 else 'unsent'}"
            for i, target in enumerate(self.targets)
        )
        for channel in ("email", "nostr", "telegram"):
            messages = [
                message for kind, message in self.notifications if kind == channel
            ]
            self.assertGreater(len(messages), 1)
            self.assertEqual("".join(messages), expected)

    def test_single_long_unicode_alias_is_not_truncated(self):
        self.targets[0]["alias"] = "⚡" * 2000 + "_" * 3000
        self.invoke()
        nostr = "".join(
            message for kind, message in self.notifications if kind == "nostr"
        )
        telegram = "".join(
            message for kind, message in self.notifications if kind == "telegram"
        )
        self.assertIn(self.targets[0]["alias"], nostr)
        self.assertEqual(telegram, nostr.replace("_", r"\_"))
        for kind, message in self.notifications:
            if kind == "telegram":
                trailing = len(message) - len(message.rstrip("\\"))
                self.assertEqual(trailing % 2, 0)

    def test_unqueued_notification_does_not_skip_other_channel(self):
        self.queued = False
        self.assertTrue(self.invoke()["ok"])
        self.assertEqual(
            [channel for channel, _ in self.notifications], ["nostr", "telegram"]
        )

    def test_claim_survives_repeat_payment_and_changed_targets(self):
        self.invoke()
        self.targets[0]["id"] = "new"
        self.assertIn("skipped", self.invoke()["data"])
        self.assertEqual(len(self.payments), 3)
        self.assertEqual(len(self.notifications), 2)

    def test_legacy_receipt_prevents_replay(self):
        self.splits.append(
            {"source_payment_hash": "incoming-hash", "source_wallet_id": "wallet-1"}
        )
        self.assertIn("skipped", self.invoke()["data"])
        self.assertEqual(self.payments, [])

    def test_failed_claim_commit_blocks_payment(self):
        self.commit_ok = False
        self.assertFalse(self.invoke()["ok"])
        self.assertEqual(self.payments, [])

    def test_lost_payment_response_never_retries(self):
        self.dispatch_error = True
        with self.assertRaisesRegex(RuntimeError, "Simulated lost payment response"):
            self.invoke()
        self.dispatch_error = False
        self.assertIn("skipped", self.invoke()["data"])
        self.assertEqual(len(self.splits), 3)
        self.assertEqual(
            {s["destination"]: (s["status"], s["amount_sat"]) for s in self.splits},
            {
                "alice@example.com": ("reserved", 500),
                "bob@example.com": ("unsent", 300),
                "charlie@example.com": ("unsent", 200),
            },
        )
        self.assertEqual(self.payments, [])

    def test_reject_invalid_limits_and_sources(self):
        for invalid in [
            {"walletId": "foreign"},
            {"maxAmount": -1},
            {"maxAmount": "invalid"},
            {"feeReserveSat": 1.1},
            {"targets": self.targets * 7},
            {"targets": [{"lnurl": "a@example.com", "percent": 1.234}]},
        ]:
            data = {"walletId": "wallet-1", **invalid}
            self.assertFalse(self.call_export("save-source", data)["ok"])

    def test_unknown_result_is_not_a_definitive_failure(self):
        self.outcomes[0] = None
        self.invoke()
        self.assertEqual(self.splits[0]["status"], "unconfirmed")
        self.assertIn("skipped", self.invoke()["data"])
        self.assertEqual(len(self.payments), 3)

    def test_not_final_and_recipient_events_ignored(self):
        for event in [
            {"pending": True},
            {"paymentHash": ""},
            {"status": "failed"},
            {"extra": {"background_payment": True}},
            {"extension": "paysplit"},
        ]:
            self.assertIn("skipped", self.invoke(**event)["data"])
        self.assertEqual(self.payments, [])

    def test_reconcile_requires_exact_identity_and_no_spending(self):
        self.invoke()
        req = {"splitId": self.splits[1]["id"]}
        self.refresh_hash = "wrong"
        self.assertFalse(self.call_export("refresh-split", req)["ok"])
        self.refresh_hash = "payment-hash"
        self.assertEqual(
            self.call_export("refresh-split", req)["data"]["status"], "success"
        )
        self.assertFalse(self.call_export("refresh-split", req)["ok"])
        self.assertEqual(len(self.payments), 3)

    def test_configured_fee_reserve_external_only(self):
        self.source["fee_reserve_sat"] = 5
        self.targets[0]["lnurl"] = "wallet:wallet-2"
        self.invoke()
        self.assertEqual(
            self.payments,
            [("wallet-2", 500), ("bob@example.com", 295), ("charlie@example.com", 195)],
        )

    def test_only_owned_non_source_wallets(self):
        self.targets = []
        for wallet in ("wallet-1", "unknown", "wallet-2"):
            result = self.call_export(
                "save-source",
                {
                    "walletId": "wallet-1",
                    "targets": [{"lnurl": "wallet:" + wallet, "percent": 10}],
                },
            )
            self.assertEqual(result["ok"], wallet == "wallet-2")

    def test_integer_msats_above_double_precision(self):
        self.targets = [dict(self.targets[0], percent=100)]
        self.source["max_amount"] = 10_000_000_000_000
        self.assertIn("skipped", self.invoke(amountMsat=10_000_000_000_000_001)["data"])
        self.invoke(amountMsat=9_999_999_999_999_999)
        self.assertEqual(self.payments, [("alice@example.com", 9_999_999_999_999)])

    def test_outgoing_fee_reserve_and_service_budget(self):
        self.minimum = 2501
        self.percent = 10
        self.source.update(service_fee_bps=100, internal_fee_bps=200)
        self.targets[1]["lnurl"] = "wallet:wallet-2"
        self.targets[2]["percent"] = 1
        self.invoke()
        self.assertEqual(
            self.payments,
            [("alice@example.com", 450), ("wallet-2", 294), ("charlie@example.com", 7)],
        )
        self.assertIn(450000, self.reserves)
        self.assertIn(7000, self.reserves)
        self.assertNotIn(1000000, self.reserves)
        self.assertNotIn(294000, self.reserves)

    def test_minimum_and_percentage_never_exceed_share(self):
        for minimum, percent in ((1234, 0), (600000, 1), (2000, 7), (0, 100)):
            with self.subTest(minimum=minimum, percent=percent):
                self.setUp()
                self.minimum = minimum
                self.percent = percent
                self.invoke(amountMsat=1000555)
                for target in self.targets:
                    budget = 1000555 * target["percent"] // 100
                    paid = dict(self.payments).get(target["lnurl"], 0)

                    def cost(sats):
                        return sats * 1000 + max(minimum, sats * 10 * percent)

                    if paid:
                        self.assertLessEqual(cost(paid), budget)
                    self.assertGreater(cost(paid + 1), budget)

    def test_invalid_service_fees(self):
        for key in ["internalFeeBps", "serviceFeeBps"]:
            for value in [-1, 0.1, 10001, "4"]:
                self.assertFalse(
                    self.call_export(
                        "save-source", {"walletId": "wallet-1", key: value}
                    )["ok"]
                )

    def test_preparation_interruption_keeps_each_share_resumable(self):
        for first in ("alice@example.com", "wallet:wallet-2"):
            with self.subTest(first=first):
                self.setUp()
                self.targets[0]["lnurl"] = first
                self.invoice_error = True
                with self.assertRaisesRegex(
                    RuntimeError, "Interrupted invoice creation"
                ):
                    self.invoke()
                self.assertEqual([s["status"] for s in self.splits], ["unsent"] * 3)
                self.assertEqual(self.payments, [])
                self.invoice_error = False
                requests = [{"splitId": s["id"]} for s in self.splits]
                for req in requests:
                    self.assertTrue(self.call_export("resume-split", req)["ok"])
                    self.assertFalse(self.call_export("resume-split", req)["ok"])
                self.assertEqual(len(self.jobs), 1)
                self.assertEqual(self.payments, [])
                for _ in range(4):
                    self.call_export("resume-queued", {})
                self.assertEqual(
                    [s["status"] for s in self.splits], ["success", "pending", "failed"]
                )
                self.assertIn("skipped", self.invoke()["data"])
                for req in requests:
                    self.assertFalse(self.call_export("resume-split", req)["ok"])
                self.assertEqual(len(self.payments), 3)

    def test_only_untouched_recipients_can_resume_after_lost_reply(self):
        self.drop_result = True
        with self.assertRaisesRegex(RuntimeError, "Interrupted after spending"):
            self.invoke()
        self.drop_result = False
        for split, expected in (
            ("split-0", False),
            ("split-1", True),
            ("split-2", True),
        ):
            self.assertEqual(
                self.call_export("resume-split", {"splitId": split})["ok"], expected
            )
        for _ in range(3):
            self.call_export("resume-queued", {})
        self.assertEqual(
            [a for a, _ in self.payments], [t["lnurl"] for t in self.targets]
        )
        req = {"splitId": "split-0"}
        for memo, amount in [("other", -500000), ("PaySplit transfer split-0", 500000)]:
            self.history = [
                record(
                    payment_hash="payment-hash",
                    tag="paysplit",
                    memo=memo,
                    amount_msat=amount,
                    timestamp=1000,
                    fee_msat=1,
                    status="success",
                )
            ]
            self.assertFalse(self.call_export("refresh-split", req)["ok"])
        self.history = [
            record(
                payment_hash="payment-hash",
                tag="paysplit",
                memo="PaySplit transfer split-0",
                amount_msat=-500000,
                timestamp=1000,
                fee_msat=1,
                status="success",
            )
        ]
        self.assertFalse(self.call_export("refresh-split", req)["ok"])
        self.refresh_msat = 500000
        self.assertEqual(
            self.call_export("refresh-split", req)["data"]["status"], "success"
        )
        self.assertEqual(len(self.payments), 3)

    def test_lost_reservation_or_result_is_not_replayed(self):
        for failure, expected_debits in [("lost_commit", 0), ("lost_result", 1)]:
            with self.subTest(failure=failure):
                self.setUp()
                setattr(self, failure, True)
                self.assertFalse(self.invoke()["ok"])
                setattr(self, failure, False)
                self.assertIn("skipped", self.invoke()["data"])
                self.assertFalse(
                    self.call_export("resume-split", {"splitId": "split-0"})["ok"]
                )
                self.assertEqual(len(self.payments), expected_debits)
                self.assertEqual(self.splits[-1]["status"], "reserved")

    def test_changed_configuration_cancel_and_failed_preparation(self):
        self.prepare_failure = True
        self.invoke()
        req = {"splitId": "split-1"}
        self.assertTrue(self.call_export("resume-split", req)["ok"])
        self.assertTrue(self.call_export("resume-split", dict(req, cancel=True))["ok"])
        self.prepare_failure = False
        self.call_export("resume-queued", {})
        self.assertTrue(self.call_export("resume-split", req)["ok"])
        self.targets[1]["lnurl"] = "changed@example.com"
        self.assertFalse(self.call_export("resume-queued", {})["ok"])
        self.assertFalse(self.call_export("resume-split", req)["ok"])
        self.source["enabled"] = False
        self.assertFalse(self.call_export("resume-split", {"splitId": "split-0"})["ok"])
        self.assertEqual(self.payments, [])

    def test_malformed_invoice_amount_prevents_dispatch(self):
        self.wrong_amount = True
        self.invoke()
        self.assertEqual(self.payments, [])
        self.assertTrue(all(s["status"] == "unsent" for s in self.splits))

    def test_unknown_host_errors_do_not_signal_final_failure(self):
        self.outcomes[0] = "denied"
        self.invoke()
        self.assertEqual(self.splits[0]["status"], "unconfirmed")
        self.assertFalse(self.call_export("resume-split", {"splitId": "split-0"})["ok"])

    def test_pending_refresh_then_failure_never_resends(self):
        self.invoke()
        req = {"splitId": "split-1"}
        for status in ("pending", "failed"):
            self.refresh_status = status
            self.assertEqual(
                self.call_export("refresh-split", req)["data"]["status"], status
            )
        self.assertFalse(self.call_export("resume-split", req)["ok"])
        self.assertEqual(len(self.payments), 3)

    def test_configuration_requests_notification_permission(self):
        config = json.loads((ROOT / "config.json").read_text())
        self.assertIn(
            "notifications.send_user_notification",
            [p["id"] for p in config["permissions"]],
        )


if __name__ == "__main__":
    unittest.main()
