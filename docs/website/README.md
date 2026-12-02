# 网页版开发手册

手机可直接用浏览器打开单文件版 `docs/website/RTOS-developer-handbook.html`。12 个章节、样式和 API 搜索都在文件内，可离线使用。普通多页面版从 `docs/website/dist/index.html` 进入。源码链接会打开工程的公开 GitHub 仓库。

从「快速开始」进入板级配置和首任务，从「业务实战」跟做采样流水线。正文右侧提供本页目录，窄屏在标题下展开。按 `Ctrl+K` 或 `/` 可搜索章节和 API，主题切换按钮可在纯白和纯黑之间切换。

在工程根目录运行以下命令。

```powershell
python -m pip install -r docs/website/requirements.txt
python -B docs/website/build.py
python -B docs/website/build.py --check
python -B docs/website/build.py --single-file
python -B docs/website/build.py --single-file --check
```

手册正文来自 [开发手册源文件](../developer/README.md)，接口契约和搜索索引来自 [API 资料](../ai/README.md)。两个版本共享正文和接口资料。单文件版使用同一文件内的链接导航，在停用 JavaScript 时仍可按目录阅读。搜索、主题手动切换和复制代码按钮由 JavaScript 提供。
