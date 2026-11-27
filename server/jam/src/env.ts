/**
 * Process settings that must exist before any other module is evaluated.
 *
 * ws would otherwise try `require('bufferutil')` and `require('utf-8-validate')`: optional
 * native add-ons resolved from the module path. We never install them, and these flags make
 * sure a planted copy is never loaded either (Node's built-ins do the same work).
 */
process.env['WS_NO_BUFFER_UTIL'] = '1';
process.env['WS_NO_UTF_8_VALIDATE'] = '1';
