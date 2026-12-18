"""Load PaySplit in an isolated LNbits dev host and replay a FakeWallet receipt."""

import asyncio
import json
import os
import socket
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

ROOT = Path(__file__).resolve().parents[1]


async def check(folder, archive):
    from fastapi import FastAPI
    from lnbits.core.crud.extensions import (
        create_installed_extension,
        create_user_extension,
    )
    from lnbits.core.crud.payments import get_standalone_payment
    from lnbits.core.crud.users import create_account
    from lnbits.core.crud.wallets import create_wallet, get_wallet
    from lnbits.core.helpers import migrate_databases, migrate_extension_database
    from lnbits.core.models.extensions import InstallableExtension, UserExtension
    from lnbits.core.services.payments import create_invoice, update_pending_payment
    from lnbits.core.wasm_ext.api.permissions import validate_wasm_extension_permissions
    from lnbits.core.wasm_ext.routes.register import register_wasm_extension
    from lnbits.core.wasm_ext.wasm.events import dispatch_wasm_invoice_paid
    from lnbits.core.wasm_ext.wasm.invoke import invoke_wasm_extension_export as invoke
    from lnbits.core.wasm_ext.wasm.loader import load_wasm_extension
    from lnbits.settings import settings
    from lnbits.wallets import get_funding_source, set_funding_source
    from lnbits.wallets.fake import FakeWallet

    set_funding_source("FakeWallet")
    fake = get_funding_source()
    assert isinstance(fake, FakeWallet)
    assert Path(settings.lnbits_data_folder).resolve() == Path(folder).resolve()
    assert not settings.lnbits_database_url
    ext = load_wasm_extension("paysplit")
    InstallableExtension.validate_archive(
        SimpleNamespace(id=ext.id, zip_path=archive, meta=None),
        json.loads((ROOT / "config.json").read_text()),
    )
    await migrate_databases()
    account = await create_account()
    source = await create_wallet(user_id=account.id, wallet_name="Source")
    target = await create_wallet(user_id=account.id, wallet_name="Recipient")
    installed = InstallableExtension(
        id=ext.id, name=ext.name, version=ext.version, active=True
    )
    installed.permissions = validate_wasm_extension_permissions(
        installed, ext.config.permissions, ext.config
    )
    await create_installed_extension(installed)
    await migrate_extension_database(installed)
    grants = {
        "wallet.payments.watch": [{"id": "watch", "wallet_id": source.id}],
        "wallet.pay_invoice_background": [
            {
                "id": "spend",
                "wallet_id": source.id,
                "max_amount": 500,
                "destination_policy": "own_wallets_only",
            }
        ],
    }
    await create_user_extension(
        UserExtension(
            user=account.id, extension=ext.id, active=True, permissions=grants
        )
    )
    await register_wasm_extension(FastAPI(), ext.id)

    async def call(name, **args):
        result = await invoke(ext.id, name, args, user=account)
        assert result["ok"], result.get("error")
        return result["data"]

    await call(
        "save-source",
        walletId=source.id,
        feeReserveSat=20,
        targets=[{"lnurl": "wallet:" + target.id, "percent": 50}],
    )
    with patch(
        "lnbits.core.services.payments.satoshis_amount_as_fiat",
        AsyncMock(return_value=1),
    ):
        invoice = await create_invoice(wallet_id=source.id, amount=1000, memo="Fixture")
        assert (await fake.pay_invoice(invoice.bolt11, 0)).ok
        pending = await get_standalone_payment(invoice.payment_hash, incoming=True)
        paid = await update_pending_payment(pending)
        assert paid.success
        await asyncio.gather(
            dispatch_wasm_invoice_paid(paid), dispatch_wasm_invoice_paid(paid)
        )
        await dispatch_wasm_invoice_paid(paid)
    recent = (await call("get-source", walletId=source.id))["recent"]
    assert len(recent) == 1, len(recent)
    assert recent[0]["status"] == "success", recent[0]
    assert recent[0]["amount_sat"] == 500
    assert (await get_wallet(target.id)).balance_msat == 500000
    assert (await get_wallet(source.id)).balance_msat == 500000
    await fake.cleanup()
    print(
        "Archive, activation, SQLite, FakeWallet, internal payment and concurrent replay OK"
    )


if __name__ == "__main__":
    sys.path.insert(0, os.environ["LNBITS_CORE_PATH"])
    archive = Path(sys.argv[1]).resolve()
    with TemporaryDirectory() as folder, patch.object(
        socket.socket, "connect", side_effect=RuntimeError("Outbound network disabled")
    ):
        os.environ.update(
            LNBITS_DATA_FOLDER=folder,
            LNBITS_DATABASE_URL="",
            LNBITS_BACKEND_WALLET_CLASS="FakeWallet",
            LNBITS_WASM_EXTENSIONS_PATH=str(ROOT.parent),
            LNBITS_EXTENSIONS_DEACTIVATE_ALL="false",
            LNBITS_EXTENSIONS_DEFAULT_INSTALL="[]",
        )
        os.chdir(folder)
        asyncio.run(check(folder, archive))
