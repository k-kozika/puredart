const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { runInThisContext } = require('node:vm');

globalThis.hookMethod = require('../js/proxy_hooks');
require('./proxy_fixture');
const filename = join(__dirname, 'proxy_test.js');
console.log(runInThisContext(readFileSync(filename, 'utf8'), { filename }));
