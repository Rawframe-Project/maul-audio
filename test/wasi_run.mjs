// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Sirac Ozmen
//
// Runs a test built for wasm32-wasi under Node's WASI
// (cmake/wasm32-wasi.cmake).
//
// usage: node wasi_run.mjs <test.wasm> [arguments]

import {readFile} from 'node:fs/promises';
import {WASI} from 'node:wasi';
import {argv, env, exit} from 'node:process';

const wasi = new WASI({version: 'preview1', args: argv.slice(2), env, preopens: {'/': '/'}, returnOnExit: true});
const module = await WebAssembly.compile(await readFile(argv[2]));
const instance = await WebAssembly.instantiate(module, {wasi_snapshot_preview1: wasi.wasiImport});
exit(wasi.start(instance));
