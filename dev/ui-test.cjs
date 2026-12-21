const assert = require('node:assert/strict')
const path = require('node:path')
const {chromium} = require(
  path.join(process.env.LNBITS_CORE_PATH, 'node_modules/playwright')
)

async function check(browser, width) {
  const page = await browser.newPage({viewport: {width, height: 900}})
  page.setDefaultTimeout(5000)
  const errors = []
  page.on('pageerror', (error) => errors.push(error.message))
  await page.route('**/*', (route) => {
    const {pathname} = new URL(route.request().url())
    if (pathname === '/') {
      return route.fulfill({
        contentType: 'text/html',
        body: `<script>
          window.calls = []
          window.addEventListener('message', event => {
            const port = event.ports[0]
            port.onmessage = ({data: req}) => {
              window.calls.push(req)
              let data = {}
              if (req.path?.endsWith('/wallets')) {
                data.wallets = [{id:'wallet', name:'Source', recipient:true}]
              } else if (req.path?.includes('/sources/wallet')) {
                data = {
                  source: {service_fee_bps: 125, internal_fee_bps: 0},
                  targets: [{lnurl:'alice@example.com',alias:'Alice',percent:50}],
                  recent: ['reserved', 'pending', 'unsent', 'failed'].map((status,i)=>({
                    id: 'share'+i, status, amount_sat:90, source_payment_hash:'a'.repeat(64),
                    target_payment_hash:i<2 ? 'b'.repeat(64) : '', destination:'alice@example.com'
                  }))
                }
              } else if (req.path?.endsWith('/resume')) {
                data = {status:req.body.cancel ? 'unsent' : 'queued'}
              } else if (req.path?.endsWith('/refresh')) {
                data = {status:'success'}
              }
              port.postMessage({id:req.id,type:'lnbits-extension:response',ok:true,data:{ok:true,data}})
            }
            port.postMessage({id:event.data.id,type:'lnbits-extension:connected'})
          })
        </script><iframe src="/paysplit" sandbox="allow-scripts" style="border:0;width:100%;height:100%"></iframe>`
      })
    }
    const assets = {
      '/paysplit': 'ui/admin.html',
      '/ext-assets/paysplit/app.css': 'static/app.css',
      '/ext-assets/paysplit/admin.js': 'static/admin.js',
      '/ext-assets/paysplit/lnbits-extension-sdk.js':
        'static/lnbits-extension-sdk.js',
      '/ext-assets/paysplit/assets/icon.png': 'static/assets/icon.png',
      '/ext-assets/paysplit/_lnbits/bundle.min.css': path.join(
        process.env.LNBITS_CORE_PATH,
        'lnbits/static/bundle.min.css'
      )
    }
    if (!assets[pathname]) return route.abort()
    return route.fulfill({path: assets[pathname]})
  })
  await page.goto('https://fixtures.invalid/')
  const frame = page.frameLocator('iframe')
  const action = (name) => frame.getByRole('button', {name, exact: true})
  await action('Resume unsent').waitFor()
  assert.equal(await frame.locator('#serviceFee').inputValue(), '1.25')
  assert.equal(await action('Resume unsent').count(), 1)
  assert.equal(await action('Check payment').count(), 2)
  assert(
    await frame
      .locator('body')
      .evaluate((el) => el.scrollWidth <= el.clientWidth)
  )
  await action('Resume unsent').click()
  await action('Cancel').click()
  assert.equal(
    await page.evaluate(
      () => calls.filter((c) => c.path?.endsWith('/resume')).length
    ),
    0
  )
  await action('Resume unsent').click()
  await action('Queue payment').click()
  await action('Cancel queued payment').click()
  await action('Resume unsent').waitFor()
  await action('Check payment').first().click()
  await frame
    .locator('#recent')
    .getByText(/success/)
    .waitFor()
  await frame.locator('#internalFee').fill('0.45')
  await frame.locator('#saveButton').click()
  await frame
    .getByText('PaySplit configuration saved.', {exact: true})
    .waitFor()
  const calls = await page.evaluate(() => window.calls)
  assert.deepEqual(
    calls
      .filter((c) => c.path?.endsWith('/resume'))
      .map((c) => [c.path, c.body.cancel]),
    [
      ['/api/v1/ext/paysplit/splits/share2/resume', false],
      ['/api/v1/ext/paysplit/splits/share2/resume', true]
    ]
  )
  const config = calls.find((c) => c.path?.endsWith('/sources')).body
  assert.equal(config.serviceFeeBps, 125)
  assert.equal(config.internalFeeBps, 45)
  assert.deepEqual(errors, [])
  await page.close()
  console.log('PaySplit controls and layout OK at', width)
}

async function main() {
  const browser = await chromium.launch()
  try {
    for (const width of [1440, 390]) await check(browser, width)
  } finally {
    await browser.close()
  }
}
main().catch((error) => {
  console.error(error)
  process.exitCode = 1
})
