# C++ Gitlet

数据结构课程设计作业一。使用 C++17 实现教学型本地版本控制。文件内容存为不可变 blob，提交保存整棵文件索引和父提交引用，分支是可移动的提交指针。

## 运行

需要 macOS 或 Linux、支持 C++17 的编译器和 Make。测试另用 Python 3 标准库。

```sh
make test
GITLET="$PWD/build/gitlet"
DEMO="$(mktemp -d)"
cd "$DEMO"
"$GITLET" init
printf 'first draft\n' > note.txt
"$GITLET" add note.txt
"$GITLET" status
"$GITLET" commit "first draft"
"$GITLET" log
```

把实验目录与其他仓库分开，可随时用 `gitlet help` 查看语法。不同进程使用同一个当前实验目录即共享状态。

| 操作 | 入口 |
| --- | --- |
| 初始化、暂存、提交 | `init`、`add FILE`、`commit "MESSAGE"` |
| 审查与查找 | `status`、`log`、`global-log`、`find "MESSAGE"` |
| 删除 | `rm FILE`、`rm-branch NAME` |
| 分支与回退 | `branch NAME`、`checkout NAME`、`reset ID` |
| 恢复单文件 | `checkout -- FILE` 或 `checkout ID -- FILE` |
| 合并 | `merge NAME` |

完整提交 ID 或不少于 4 位的唯一十六进制前缀可用于历史定位。单文件 checkout 显式覆盖目标文件。切换分支、reset 和 merge 会拒绝覆盖同名未跟踪文件和变动路径上的本地修改，并要求暂存区为空。成功 merge 处理祖先、快进、无冲突合并和文本冲突。文本冲突保存标记并生成双父提交，随后可编辑冲突文件，再 `add` 和 `commit`。

## 实现

- `.gitlet/blobs/` 和 `.gitlet/commits/` 按 SHA-1 存放不可变对象。存储命中时校验实际字节，读取时重新计算哈希。SHA-1 用于兼容课程中的对象标识。
- `.gitlet/state` 保存当前分支、全部分支指针和暂存变更。用有序映射排序输出、建立稳定序列化并支持对数级文件索引查询。删除项以单独标记表示。
- `add` 固化调用时的字节。提交复用未变化 blob，把索引合并为新快照。首次提交使用零时间戳。
- `log` 沿第一父指针输出。合并在双亲 DAG 做两次 BFS，排除已被更新共同祖先支配的候选，再按距离与哈希稳定选择分裂点。
- 互斥锁保护命令间写并发。工作目录更新先检查所有路径，再执行逐文件替换，最后提交元数据。捕获运行期写入错误时回滚已更新文件。进程崩溃可能中断多文件事务，仓库格式用于课程单机实验。
- 文件范围是当前目录的常规文件，文件名允许空格，支持二进制 blob；二进制双方冲突会停止合并。该项目实现本地命令和自己的磁盘格式。

## 交付

- [实验报告](docs/实验报告.docx)
- [讲解视频](docs/讲解视频.mp4)
- [课程 Gitlet 设计说明](https://my.feishu.cn/docx/UgJXdY53KoqDOAxHw8zcA10Sn9g)
