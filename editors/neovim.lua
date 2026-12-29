-- Load with dofile("/path/to/z/editors/neovim.lua") after building z-lsp.
local root = vim.fn.fnamemodify(debug.getinfo(1, "S").source:sub(2), ":p:h:h")
local server = root .. (vim.fn.has("win32") == 1 and "/z-lsp.exe" or "/z-lsp")

vim.filetype.add({ extension = { z = "z" } })
vim.api.nvim_create_autocmd("FileType", {
  group = vim.api.nvim_create_augroup("ZLanguageServer", { clear = true }),
  pattern = "z",
  callback = function(ev)
    vim.lsp.start({
      name = "z-lsp",
      cmd = { server, "--stdio" },
      root_dir = vim.fn.fnamemodify(ev.file, ":p:h"),
    }, { bufnr = ev.buf })
  end,
})
