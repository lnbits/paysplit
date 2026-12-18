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

    def start(self, store):
        self.assertIsNone(self.tx)
        self.tx = "tx"
        return record(tx_id=self.tx)

    def finish(self, store, request):
        self.assertEqual(self.tx, getattr(request, "tx-id"))
        self.tx = None
        return record(ok=self.commit_ok)

    def storage_get(self, store, request):
        self.assertEqual(getattr(request, "tx-id"), self.tx)
        if request.table == "claims":
            item = self.claims.get(request.id)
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
            if row["status"] == "unsent":
                self.assertEqual(self.tx, "tx")
                self.assertFalse(self.payments)
            else:
                self.assertIsNone(self.tx)
                self.calls.append("reserve" if row["status"] == "reserved" else "save")
            self.splits = [s for s in self.splits if s["id"] != row["id"]]
            self.splits.append(row)
        return record(ok=True)

    def refresh(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        return record(
            checking_id="checking-id",
            payment_hash=self.refresh_hash,
            status="success",
            amount_msat=300000,
            pending=False,
            success=True,
        )

    def invoice(self, store, request):
        self.assertIsNone(self.tx)
        split = next(s for s in self.splits if s["id"] == getattr(request, "source-id"))
        self.assertEqual(split["recipient_wallet"], "wallet-2")
        self.assertEqual(split["status"], "reserved")
        self.assertEqual(request.amount, 500)
        return record(payment_hash="internal", payment_request="ln-test")

    def pay_invoice(self, store, request):
        self.assertEqual(getattr(request, "payment-request"), "ln-test")
        self.assertEqual(getattr(request, "max-sat"), 500)
        self.payments.append(("wallet-2", 500))
        return record(
            ok=True,
            error=None,
            checking_id="checking-id",
            payment_hash="internal",
            status="success",
            amount_msat=500000,
            fee_msat=0,
            pending=False,
            success=True,
        )

    def pay_lnurl(self, store, request):
        self.assertEqual(getattr(request, "wallet-id"), "wallet-1")
        self.assertIsNone(self.tx)
        self.assertTrue(self.claims)
        self.assertEqual(self.splits[-1]["status"], "reserved")
        if self.dispatch_error:
            raise RuntimeError("Simulated lost payment response")
        outcome = self.outcomes[len(self.payments)]
        self.calls.append("pay")
        self.payments.append((request.lnurl, request.amount))
        return record(
            ok=outcome != "fail",
            error="Payment failed" if outcome == "fail" else None,
            checking_id="checking-id",
            payment_hash="payment-hash",
            status=outcome,
            amount_msat=int(request.amount * 1000),
            fee_msat=0,
            pending=outcome == "pending",
            success=outcome == "success",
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
            with root.add_instance("lnbits:extension/host") as host:
                for name, handler in {
                    "storage-start-transaction": self.start,
                    "storage-commit-transaction": self.finish,
                    "storage-rollback-transaction": self.finish,
                    "refresh-payment": self.refresh,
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
        self.invoke()
        expected = "Received amount: 1000 sats" + "".join(
            f"\nSplit {i + 1}: {target['alias']} 10 sats. pending"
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

    def test_configuration_requests_notification_permission(self):
        config = json.loads((ROOT / "config.json").read_text())
        self.assertIn(
            "notifications.send_user_notification",
            [p["id"] for p in config["permissions"]],
        )


if __name__ == "__main__":
    unittest.main()
