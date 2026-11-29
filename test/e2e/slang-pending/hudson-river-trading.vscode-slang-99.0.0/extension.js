// vscode-port e2e stand-in (link-slang-pending): the slang extension 0.3.3 awaits its "install slang-server?" prompt
// inside activate(); with nobody answering, activate() never settles. This one does exactly that, deterministically.
exports.activate = () => new Promise(() => {});
exports.deactivate = () => {};
