# PaySplit 0.3.0 development prerelease

[PaySplit](https://github.com/lnbits/splitpayments) can now send shares to other owned Lightning wallets and refresh pending transfers. An atomic receipt claim records all planned shares before dispatch and prevents automatic resends after an interruption.

Approve storage transactions, payment refresh and policy-bound public invoices on upgrade. Wallet watches and background spending still require per-wallet grants. Check reserved and uncertain transfers against wallet history before taking manual action. The optional fixed reserve does not cap routing fees.

Requires LNbits 1.8.0-rc1 with the APIs in [tested dev commit 1e19454393](https://github.com/lnbits/lnbits/commit/1e19454393f2f3b8479ec2decd1e1ff636c20ea8). Earlier builds with the same version may lack required APIs. Install the attached ZIP after verifying `SHA256SUMS`. Tests use an isolated FakeWallet environment.
