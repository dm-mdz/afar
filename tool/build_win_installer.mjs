#!/usr/bin/env node
/**
 * Build Afar Windows NSIS installer (modeled after BotFlow_C/tool/build_win_installer.mjs).
 *
 * Usage:
 *   node tool/build_win_installer.mjs [--dry-run] [--trace] [--exe <path>] [--vdd-dir <path>] [--version <ver>]
 */
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = fileURLToPath(new URL('..', import.meta.url));

function fail(code, detail) {
  throw Object.assign(new Error(`${code}: ${detail}`), { code });
}

function sha256(file) {
  return createHash('sha256').update(fs.readFileSync(file)).digest('hex');
}

function safeStat(file) {
  const absolute = path.resolve(file);
  const root = path.parse(absolute).root;
  let current = root;
  let stat = fs.lstatSync(root, { throwIfNoEntry: false });
  for (const part of absolute.slice(root.length).split(path.sep).filter(Boolean)) {
    current = path.join(current, part);
    stat = fs.lstatSync(current, { throwIfNoEntry: false });
    if (!stat) fail('PACK_E_MISSING', current);
    if (stat.isSymbolicLink()) fail('PACK_E_PATH', `link or junction forbidden: ${current}`);
  }
  return stat;
}

function inspectPeX64(file) {
  const stat = safeStat(file);
  if (!stat.isFile() || stat.size < 64) fail('PACK_E_IDENTITY', `invalid PE file: ${file}`);
  const data = fs.readFileSync(file);
  if (data.toString('ascii', 0, 2) !== 'MZ') fail('PACK_E_IDENTITY', `missing MZ header: ${file}`);
  const offset = data.readUInt32LE(60);
  if (
    offset < 64 ||
    offset + 26 > data.length ||
    data.readUInt32LE(offset) !== 0x4550 ||
    data.readUInt16LE(offset + 4) !== 0x8664 ||
    data.readUInt16LE(offset + 24) !== 0x20b ||
    (data.readUInt16LE(offset + 22) & 0x2002) !== 0x0002
  ) {
    fail('PACK_E_IDENTITY', `expected PE32+ x64 executable: ${file}`);
  }
  return { format: 'pe', arch: 'x64', bytes: stat.size };
}

function fileVersion(file, property) {
  const script = '(Get-Item -LiteralPath $env:AFAR_INSPECT_FILE).VersionInfo.' + property;
  const ps = path.join(
    process.env.SystemRoot ?? 'C:/Windows',
    'System32',
    'WindowsPowerShell',
    'v1.0',
    'powershell.exe',
  );
  return execFileSync(ps, ['-NoLogo', '-NoProfile', '-NonInteractive', '-Command', script], {
    env: { ...process.env, AFAR_INSPECT_FILE: file },
    encoding: 'utf8',
    windowsHide: true,
  }).trim();
}

function gitCommit(repo) {
  try {
    return execFileSync('git', ['rev-parse', 'HEAD'], {
      cwd: repo,
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'pipe'],
      windowsHide: true,
    }).trim();
  } catch {
    return 'unknown';
  }
}

function readRepoVersion(repo) {
  const hdr = path.join(repo, 'src', 'af_modules.h');
  if (!fs.existsSync(hdr)) fail('PACK_E_VERSION', `missing version header: ${hdr}`);
  const text = fs.readFileSync(hdr, 'utf8');
  const match = text.match(/#\s*define\s+AF_VERSION\s+"(\d+\.\d+\.\d+)"/);
  if (!match) fail('PACK_E_VERSION', `AF_VERSION not found in ${hdr}`);
  return match[1];
}

function findCompiler(dir, depth = 0) {
  if (depth > 4 || !dir || !fs.existsSync(dir)) return null;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isFile() && entry.name.toLowerCase() === 'makensis.exe') return full;
    if (entry.isDirectory()) {
      const found = findCompiler(full, depth + 1);
      if (found) return found;
    }
  }
  return null;
}

function resolveCompiler() {
  if (process.env.MAKENSIS_BIN) {
    const file = process.env.MAKENSIS_BIN;
    if (!path.isAbsolute(file) || !safeStat(file).isFile()) {
      fail('PACK_E_COMPILER', `invalid MAKENSIS_BIN: ${file}`);
    }
    return file;
  }
  const roots = [
    process.env.LOCALAPPDATA && path.join(process.env.LOCALAPPDATA, 'Programs', 'NSIS'),
    'C:/Program Files (x86)/NSIS',
    'C:/Program Files/NSIS',
    process.env.LOCALAPPDATA && path.join(process.env.LOCALAPPDATA, 'electron-builder', 'Cache'),
  ];
  const found = roots.filter(Boolean).map((root) => findCompiler(root)).find(Boolean);
  if (found) return found;
  try {
    const whereOut = execFileSync('where.exe', ['makensis.exe'], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'ignore'],
      windowsHide: true,
    }).trim();
    const first = whereOut.split(/\r?\n/).find(Boolean);
    if (first && fs.existsSync(first)) return first;
  } catch {
    // fall through
  }
  fail('PACK_E_COMPILER', 'makensis.exe not found (install NSIS or set MAKENSIS_BIN)');
}

function inspectPeX64Dll(file) {
  const stat = safeStat(file);
  if (!stat.isFile() || stat.size < 64) fail('PACK_E_VDD', `invalid PE DLL: ${file}`);
  const data = fs.readFileSync(file);
  if (data.toString('ascii', 0, 2) !== 'MZ') fail('PACK_E_VDD', `missing MZ header: ${file}`);
  const offset = data.readUInt32LE(60);
  if (
    offset < 64 ||
    offset + 26 > data.length ||
    data.readUInt32LE(offset) !== 0x4550 ||
    data.readUInt16LE(offset + 4) !== 0x8664 ||
    data.readUInt16LE(offset + 24) !== 0x20b ||
    (data.readUInt16LE(offset + 22) & 0x2002) !== 0x2002
  ) {
    fail('PACK_E_VDD', `expected PE32+ x64 DLL: ${file}`);
  }
  return { format: 'pe-dll', arch: 'x64', bytes: stat.size };
}

function resolveVddDir(repo, explicitDir) {
  const candidates = explicitDir
    ? [path.resolve(repo, explicitDir)]
    : [
        path.join(repo, 'build', 'vdd-pkg'),
        path.join(repo, 'build', 'release', 'driver', 'AfarVDD'),
        path.join(repo, 'driver', 'win', 'AfarVDD', 'build', 'Release'),
        path.join(repo, 'driver', 'win', 'AfarVDD', 'x64', 'Release'),
      ];
  for (const dir of candidates) {
    if (fs.existsSync(path.join(dir, 'AfarVDD.inf'))) {
      for (const req of ['AfarVDD.inf', 'AfarVDD.dll', 'AfarVDD.cat']) {
        const reqPath = path.join(dir, req);
        if (!fs.existsSync(reqPath) || !safeStat(reqPath).isFile()) {
          fail('PACK_E_VDD', `incomplete AfarVDD package in ${dir}: missing ${req}`);
        }
      }
      inspectPeX64Dll(path.join(dir, 'AfarVDD.dll'));
      return dir;
    }
  }
  if (explicitDir) {
    fail('PACK_E_VDD', `AfarVDD.inf not found in --vdd-dir: ${explicitDir}`);
  }
  return null;
}

function collectFiles(dir, baseDir = dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      out.push(...collectFiles(full, baseDir));
    } else if (entry.isFile()) {
      out.push(path.relative(baseDir, full).split(path.sep).join('/'));
    } else {
      fail('PACK_E_PATH', `non-regular file in staging: ${full}`);
    }
  }
  return out.sort();
}

function copyTree(srcDir, dstDir) {
  fs.mkdirSync(dstDir, { recursive: true });
  for (const entry of fs.readdirSync(srcDir, { withFileTypes: true })) {
    const src = path.join(srcDir, entry.name);
    const dst = path.join(dstDir, entry.name);
    if (entry.isDirectory()) copyTree(src, dst);
    else if (entry.isFile()) fs.copyFileSync(src, dst);
  }
}

function stagePayload({ repo, unpacked, exePath, vddDir, version, commit }) {
  fs.rmSync(unpacked, { recursive: true, force: true });
  fs.mkdirSync(unpacked, { recursive: true });

  fs.copyFileSync(exePath, path.join(unpacked, 'afar-agent.exe'));
  for (const doc of ['LICENSE', 'NOTICE']) {
    const srcDoc = path.join(repo, doc);
    if (fs.existsSync(srcDoc) && fs.statSync(srcDoc).isFile()) {
      fs.copyFileSync(srcDoc, path.join(unpacked, doc));
    }
  }

  let hasVdd = false;
  if (vddDir) {
    copyTree(vddDir, path.join(unpacked, 'driver', 'AfarVDD'));
    hasVdd =
      fs.existsSync(path.join(unpacked, 'driver', 'AfarVDD', 'AfarVDD.inf')) &&
      fs.existsSync(path.join(unpacked, 'driver', 'AfarVDD', 'AfarVDD.dll')) &&
      fs.existsSync(path.join(unpacked, 'driver', 'AfarVDD', 'AfarVDD.cat'));
  }

  const relFiles = collectFiles(unpacked);
  const artifacts = relFiles.map((rel) => {
    const full = path.join(unpacked, ...rel.split('/'));
    const stat = safeStat(full);
    return {
      path: rel,
      kind: rel.toLowerCase().endsWith('.exe') ? 'exec' : 'resource',
      bytes: stat.size,
      sha256: sha256(full),
    };
  });

  const manifest = {
    schemaVersion: 1,
    productName: 'Afar',
    productVersion: version,
    target: 'win32-x64',
    commit,
    hasVdd,
    builtAt: new Date().toISOString(),
    artifacts,
  };
  const manifestPath = path.join(unpacked, 'release-manifest.json');
  fs.writeFileSync(manifestPath, JSON.stringify(manifest, null, 2) + '\n', 'utf8');
  return { manifest, manifestPath, hasVdd };
}

function verifyBuildRes(repo) {
  const required = [
    'installer.nsi',
    'installer-transaction.ps1',
    'installer-sidebar.bmp',
    'installer-header.bmp',
    'icon.ico',
  ];
  for (const name of required) {
    const file = path.join(repo, 'build-res', name);
    if (!safeStat(file).isFile()) fail('PACK_E_RES', `missing build-res/${name}`);
  }
}

function writeCandidate(pending, destination, manifest, manifestPath) {
  const stat = safeStat(pending);
  const version = manifest.productVersion;
  const fVer = fileVersion(pending, 'FileVersion');
  const pVer = fileVersion(pending, 'ProductVersion');
  if (!stat.isFile() || !stat.size || fVer !== `${version}.0` || pVer !== version) {
    fail(
      'PACK_E_INVENTORY',
      `installer version mismatch (got FileVersion=${fVer}, ProductVersion=${pVer}, expected ${version}.0 / ${version})`,
    );
  }
  fs.renameSync(pending, destination);
  const report = {
    schemaVersion: 1,
    productName: 'Afar',
    target: manifest.target,
    commit: manifest.commit,
    version,
    hasVdd: manifest.hasVdd,
    builtAt: manifest.builtAt,
    candidate: {
      name: path.basename(destination),
      bytes: stat.size,
      sha256: sha256(destination),
    },
    staged: {
      name: 'release-manifest.json',
      sha256: sha256(manifestPath),
    },
  };
  fs.writeFileSync(destination + '.json', JSON.stringify(report, null, 2) + '\n', 'utf8');
  console.log(
    `[build_win_installer] PASS: ${report.candidate.name} (${stat.size} bytes) SHA256=${report.candidate.sha256}`,
  );
  return { destination, report };
}

export function buildWindowsInstaller({
  repo = ROOT,
  dryRun = false,
  trace = false,
  exe = null,
  vddDir = null,
  version = null,
} = {}) {
  if (process.platform !== 'win32') {
    fail('PACK_E_PLATFORM', 'the Windows installer must be built on Windows');
  }
  verifyBuildRes(repo);

  const resolvedVersion = version ?? readRepoVersion(repo);
  if (!/^\d+\.\d+\.\d+$/.test(resolvedVersion)) {
    fail('PACK_E_VERSION', `expected semantic version X.Y.Z, got: ${resolvedVersion}`);
  }

  const exePath = path.resolve(repo, exe ?? path.join('build', 'release', 'afar-agent.exe'));
  const pe = inspectPeX64(exePath);
  const appFileVer = fileVersion(exePath, 'FileVersion');
  const appProdVer = fileVersion(exePath, 'ProductVersion');
  const validVers = new Set([resolvedVersion, `${resolvedVersion}.0`]);
  if (!validVers.has(appFileVer) || !validVers.has(appProdVer)) {
    fail(
      'PACK_E_INVENTORY',
      `afar-agent.exe version mismatch (FileVersion=${appFileVer}, ProductVersion=${appProdVer}, expected ${resolvedVersion})`,
    );
  }

  const resolvedVddDir = resolveVddDir(repo, vddDir);
  const commit = gitCommit(repo);
  const releaseDir = path.join(repo, 'release');
  const unpacked = path.join(releaseDir, 'win-unpacked');
  fs.mkdirSync(releaseDir, { recursive: true });

  const { manifest, manifestPath, hasVdd } = stagePayload({
    repo,
    unpacked,
    exePath,
    vddDir: resolvedVddDir,
    version: resolvedVersion,
    commit,
  });

  console.log(
    `[build_win_installer] Staged afar-agent.exe (${pe.arch}, ${pe.bytes} bytes, v${resolvedVersion}), hasVdd=${hasVdd}`,
  );

  if (dryRun) {
    console.log(`[build_win_installer] DRY-RUN PASS: ${unpacked}`);
    return { manifest, unpacked };
  }

  const compiler = resolveCompiler();
  const destination = path.join(releaseDir, `Afar Setup ${resolvedVersion}.exe`);
  const temp = fs.mkdtempSync(path.join(releaseDir, '.nsis-'));
  const pending = path.join(temp, path.basename(destination));
  try {
    const nsisArgs = [
      ...(trace ? ['/V4'] : []),
      '/WX',
      '/INPUTCHARSET',
      'UTF8',
      `/DAPP_VERSION=${resolvedVersion}`,
      `/DSTAGE_DIR=${unpacked}`,
      `/DOUT_FILE=${pending}`,
      `/DHAS_VDD=${hasVdd ? '1' : '0'}`,
      path.join(repo, 'build-res', 'installer.nsi'),
    ];
    const compilerLog = execFileSync(compiler, nsisArgs, {
      cwd: repo,
      stdio: trace ? 'pipe' : 'inherit',
      encoding: 'utf8',
      windowsHide: true,
    });
    return { ...writeCandidate(pending, destination, manifest, manifestPath), compiler, compilerLog };
  } finally {
    fs.rmSync(temp, { recursive: true, force: true });
  }
}

function parseArgs(argv) {
  const opts = { dryRun: false, trace: false, exe: null, vddDir: null, version: null };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === '--dry-run') opts.dryRun = true;
    else if (arg === '--trace') opts.trace = true;
    else if (arg === '--exe' && i + 1 < argv.length) opts.exe = argv[++i];
    else if (arg === '--vdd-dir' && i + 1 < argv.length) opts.vddDir = argv[++i];
    else if (arg === '--version' && i + 1 < argv.length) opts.version = argv[++i];
    else {
      fail(
        'PACK_E_ARGS',
        'usage: node tool/build_win_installer.mjs [--dry-run] [--trace] [--exe <path>] [--vdd-dir <path>] [--version <ver>]',
      );
    }
  }
  return opts;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    buildWindowsInstaller(parseArgs(process.argv.slice(2)));
  } catch (error) {
    console.error(`[build_win_installer] ${error.message}`);
    process.exitCode = 1;
  }
}
