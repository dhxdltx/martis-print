/*
 * Drive the status page's own JavaScript against a real device, without a
 * browser.
 *
 * Why this exists: the panel's service buttons stopped working when LuCI
 * rewrote its client library.  The new XHR.post()/XHR.get() take
 * (url, data, options) and return a promise -- a callback in the third slot is
 * silently dropped -- so a page written against the old API gets no reply, no
 * alert and no refresh.  This harness runs the *rendered* page script (fetched
 * from the device, so all LuCI template tags are already substituted) in a
 * Node vm with a fake DOM and an XHR that reproduces the new contract: JSON
 * body, promise, third argument ignored.  If the page's helpers are right the
 * action lands on the device and no alert fires.
 *
 *   node bench/page_ctrl_test.js <page.html> <sid> [action ...]
 *
 * The real luci.js cannot be loaded here (it needs a browser), so the XHR
 * shim above *is* the contract under test -- it is copied from the device's
 * own /www/luci-static/resources/luci.js, not invented.
 */
const fs = require('fs');
const vm = require('vm');
const http = require('http');

const pageFile = process.argv[2];
const SID = process.argv[3];
const actions = process.argv.slice(4);

const HOST = process.env.DEV_HOST || '192.168.1.51';
const BASE = '/cgi-bin/luci/admin/services/martis-print';

const html = fs.readFileSync(pageFile, 'utf8');
const blocks = [...html.matchAll(/<script type="text\/javascript">([\s\S]*?)<\/script>/g)];
if (!blocks.length) {
	console.error('no inline script found in ' + pageFile);
	process.exit(1);
}
const code = blocks.filter(b => /function ctrl/.test(b[1])).pop()[1];

/* --- XHR shim: the current LuCI contract ------------------------------ */
function req(method, url, body) {
	return new Promise((resolve, reject) => {
		const headers = { Cookie: 'sysauth_http=' + SID };
		if (body != null) headers['Content-Type'] = 'application/json';
		const r = http.request({ host: HOST, port: 80, path: url, method, headers }, res => {
			let data = '';
			res.setEncoding('utf8');
			res.on('data', c => { data += c; });
			res.on('end', () => resolve({
				status: res.statusCode,
				ok: res.statusCode >= 200 && res.statusCode <= 299,
				json: () => JSON.parse(data),
				text: () => data,
			}));
		});
		r.on('error', reject);
		if (body != null) r.write(body);
		r.end();
	});
}

const XHR = {
	post: (url, data /* , options -- no longer a callback */) =>
		req('POST', url, JSON.stringify(data)),
	get: (url) => req('GET', url),
	poll: () => null,
};

/* --- minimal DOM ------------------------------------------------------ */
const elts = {};
function elt(id) {
	if (!elts[id]) {
		elts[id] = {
			id, innerHTML: '', value: '1', disabled: false, className: '',
			appendChild() {}, insertAdjacentHTML() {},
		};
	}
	return elts[id];
}

const alerts = [];
const ctx = {
	XHR,
	document: {
		getElementById: elt,
		createElement: () => ({ text: '', value: '', appendChild() {} }),
	},
	alert: m => alerts.push(String(m)),
	setTimeout: (f, t) => setTimeout(f, Math.min(t, 30)),
	clearTimeout,
	location: { protocol: 'http:', host: HOST },
	console,
};

vm.createContext(ctx);
vm.runInContext(code, ctx, { filename: 'status.htm' });

(async () => {
	for (const a of actions) {
		const before = alerts.length;
		ctx.ctrl('martis-print', a);
		await new Promise(r => setTimeout(r, 1500));
		const st = JSON.parse((await req('GET', BASE + '/status_json')).text());
		const list = (st.software && Array.isArray(st.software.services))
			? st.software.services : [];
		const svc = list.find(s => s.name === 'martis-print') || {};
		console.log(a.padEnd(8)
			+ ' alerts=' + (alerts.length - before)
			+ ' running=' + svc.running
			+ ' enabled=' + svc.enabled);
		if (alerts.length > before) {
			console.log('  alert: ' + alerts.slice(before).join(' | '));
		}
	}
	if (alerts.length) {
		console.log('ALERTS: ' + alerts.join(' | '));
		process.exit(2);
	}
	process.exit(0);
})();
