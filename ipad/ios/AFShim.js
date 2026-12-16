/**
 * @file AFShim.js
 * @brief WKUserScript (AtDocumentStart) shim bridging window.__TAURI__.core.invoke
 *        to WKScriptMessageHandlerWithReply (afarBridge). Matches DD-06 §2.1 verbatim.
 */
'use strict';

window.__TAURI__ = {
  core: {
    invoke(cmd, args) {
      return window.webkit.messageHandlers.afarBridge
        .postMessage({ cmd: String(cmd), args: args || {} })
        .then((r) => {
          if (r && r.ok) return r.data;
          return Promise.reject((r && r.err) || { code: 'internal', message: '未知错误' });
        });
    },
  },
};
