Kernel 3 输入输出矩阵保存格式说明（每10次Schur调用抽样1次）
========================
文件1: kernel3_input.csv
字段说明：
1) call_id            : Schur 调用序号
2) timestamp          : 本地时间
3) mat_id             : 当前更新的 H_schur 块坐标 (i1,i2)
4) B_i1l              : 输入 B_{i1,l}
5) D_inv              : 输入 D_l^{-1}
6) B_i2l_T            : 输入 B_{i2,l}^T

文件2: kernel3_output.csv
字段说明：
1) call_id            : Schur 调用序号
2) timestamp          : 本地时间
3) mat_id             : 当前更新的 H_schur 块坐标 (i1,i2)
4) product            : 输出 B_{i1,l} * D_l^{-1} * B_{i2,l}^T

说明：
- 仅在 call_id 为 10 的倍数时写入 CSV。
- 每条记录对应一个 H_schur 块更新。
- 新增字段 kernel3Index: 全局唯一记录索引。
- 矩阵字符串格式为：[a11,a12,...,a1n],[a21,a22,...]。
