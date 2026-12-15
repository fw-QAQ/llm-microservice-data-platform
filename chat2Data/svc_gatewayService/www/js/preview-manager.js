// 预览修改管理器 - 处理临时表数据预览功能
const PreviewManager = {
    // 状态管理
    isPreviewMode: false,
    excelPreviewFileId: null, // 修改预览仅对当前工作簿生效，切换文件时不沿用旧状态。
    get isExcelPreviewMode() {
        return !!this.excelPreviewFileId && this.excelPreviewFileId === APP_STATE.currentFile?.id;
    },
    hasModifications: false,
    modifiedTables: new Set(),
    currentConnectionId: null,

    // 拖拽相关
    draggedElement: null,
    dragOffset: { x: 0, y: 0 },

    // 初始化
    init() {
        console.log('[PreviewManager] ======= 初始化预览管理器 =======');
        console.log('[PreviewManager] 当前CONFIG:', CONFIG);
        console.log('[PreviewManager] 当前APP_STATE:', APP_STATE);
        console.log('[PreviewManager] DOM内容加载状态:', document.readyState);

        // 恢复按钮位置
        this.restoreButtonPositions();

        this.bindEvents();
        console.log('[PreviewManager] 事件绑定完成');

        // 初始化时设置正确的currentConnectionId（但不立即检查修改状态，避免干扰聊天功能）
        const currentPage = this.getCurrentPage();
        if (currentPage === 'database' && APP_STATE.databases?.current?.connectionId) {
            this.currentConnectionId = APP_STATE.databases.current.connectionId;
            console.log('[PreviewManager] 初始化时设置数据库connectionId:', this.currentConnectionId);
        } else if (currentPage === 'excel') {
            this.currentConnectionId = 'excel_default';
            console.log('[PreviewManager] 初始化时设置Excel默认connectionId:', this.currentConnectionId);
        }

        // 只更新按钮可见性，不立即检查修改状态（避免初始化时发送请求干扰聊天功能）
        this.updateButtonVisibility();
        
        console.log('[PreviewManager] 初始化完成 =======');

        // 验证关键方法是否存在
        console.log('[PreviewManager] 方法检查:', {
            toggleExcelPreviewMode: typeof this.toggleExcelPreviewMode === 'function',
            togglePreviewMode: typeof this.togglePreviewMode === 'function',
            hasExcelFile: typeof this.hasExcelFile === 'function'
        });
    },

    // 绑定事件
    bindEvents() {
        console.log('[PreviewManager] 绑定事件监听器');

        // 监听数据库连接变化
        document.addEventListener('databaseConnected', (event) => {
            console.log('[PreviewManager] 收到databaseConnected事件:', event.detail);
            this.currentConnectionId = event.detail.connectionId;
            console.log('[PreviewManager] 设置currentConnectionId:', this.currentConnectionId);
            this.updateButtonVisibility();
            this.checkModificationStatus();
        });

        // 监听文件加载事件（用于Excel文件）
        document.addEventListener('excelFileLoaded', (event) => {
            console.log('[PreviewManager] 收到excelFileLoaded事件');
            if (event.detail.fileId !== this.excelPreviewFileId) {
                this.excelPreviewFileId = null;
                this.removeExcelPreviewModeStyles();
                this.updateButtonText();
            }
            // Excel文件加载时，设置默认连接并检查修改状态
            const currentPage = this.getCurrentPage();
            if (currentPage === 'excel') {
                this.currentConnectionId = 'excel_default';
                console.log('[PreviewManager] Excel文件加载，设置默认连接ID');

                // 立即检查修改状态
                setTimeout(() => {
                    this.checkModificationStatus();
                }, 500); // 给后端一些处理时间
            }
        });

        // 监听AI消息完成（通过监听消息完成事件）
        document.addEventListener('messageCompleted', (event) => {
            console.log('[PreviewManager] 收到messageCompleted事件');
            const { content, messageId } = event.detail;
            this.onMessageCompleted(content, messageId);
        });

        // 监听页面切换
        document.addEventListener('pageChanged', (event) => {
            console.log('[PreviewManager] 收到pageChanged事件:', event.detail);

            // 页面切换时更新connectionId
            const page = event.detail.page;
            if (page === 'database') {
                this.currentConnectionId = APP_STATE.databases?.current?.connectionId;
                console.log('[PreviewManager] 切换到数据库页面，connectionId:', this.currentConnectionId);
            } else if (page === 'excel') {
                // Excel页面使用默认连接
                this.currentConnectionId = 'excel_default';
                console.log('[PreviewManager] 切换到Excel页面，使用默认连接');
            }

            // 页面切换时更新按钮显示状态
            setTimeout(() => {
                this.updateButtonVisibility();
            }, 100); // 延迟执行，确保页面切换完成
        });

        // 监听Excel文件上传完成
        document.addEventListener('excelFileLoaded', (event) => {
            console.log('[PreviewManager] 收到excelFileLoaded事件');
            // Excel文件加载完成后，检查是否需要显示按钮
            setTimeout(() => {
                this.updateButtonVisibility();
            }, 200);
        });

        // 拖拽事件监听
        this.bindDragEvents();

        console.log('[PreviewManager] 事件监听器绑定完成');
    },

    // 检查修改状态
    async checkModificationStatus() {
        console.log('[PreviewManager] checkModificationStatus被调用');

        if (!this.currentConnectionId) {
            this.currentConnectionId = APP_STATE.databases?.current?.connectionId;
            console.log('[PreviewManager] 从APP_STATE获取connectionId:', this.currentConnectionId);
        }

        // 如果还是没有connectionId，尝试使用默认的Excel连接
        if (!this.currentConnectionId) {
            const currentPage = this.getCurrentPage();
            if (currentPage === 'excel') {
                this.currentConnectionId = 'excel_default';
                console.log('[PreviewManager] 使用默认Excel连接ID:', this.currentConnectionId);
            }
        }

        if (!this.currentConnectionId) {
            console.log('[PreviewManager] 没有connectionId，设置无修改');
            this.setHasModifications(false);
            return;
        }

        try {
            console.log('[PreviewManager] 开始检查修改状态，connectionId:', this.currentConnectionId);

            const response = await this.callGetConnectionStatus(this.currentConnectionId);
            console.log('[PreviewManager] API响应:', response);

            if (response.success) {
                const hasMods = response.result?.hasModifications || false;
                const tempTables = response.result?.tempTables || [];

                this.modifiedTables = new Set(tempTables);
                this.setHasModifications(hasMods);

                console.log('[PreviewManager] 修改状态检查完成:', { hasMods, tempTables });
            } else {
                console.warn('[PreviewManager] 检查修改状态失败:', response.message);
                this.setHasModifications(false);
            }
        } catch (error) {
            console.error('[PreviewManager] 检查修改状态异常:', error);
            this.setHasModifications(false);
        }
    },

    // 调用后端GetConnectionStatus接口
    async callGetConnectionStatus(connectionId) {
        console.log('[PreviewManager] 准备调用GetConnectionStatus API');

        const requestId = generateRequestId();
        const sessionId = SessionManager.getSessionId() || '';
        const url = `${CONFIG.API_BASE_URL}/api/db/connection/status`;
        const body = {
            requestId,
            sessionId,
            dbConnectId: connectionId
        };

        console.log('[PreviewManager] API请求URL:', url);
        console.log('[PreviewManager] 请求参数:', { requestId, sessionId: sessionId || 'EMPTY', connectionId });
        console.log('[PreviewManager] SessionManager状态:', {
            hasSessionManager: typeof SessionManager !== 'undefined',
            getSessionIdMethod: typeof SessionManager?.getSessionId,
            sessionIdValue: SessionManager?.getSessionId?.()
        });

        try {
            console.log('[PreviewManager] 发起网络请求...');
            console.time('[PreviewManager] GetConnectionStatus请求耗时');

            const result = await apiRequest(url, {
                method: 'POST',
                body: JSON.stringify(body)
            });

            console.timeEnd('[PreviewManager] GetConnectionStatus请求耗时');
            console.log('[PreviewManager] API响应结果:', result);
            console.log('[PreviewManager] API响应状态:', result.success ? '成功' : '失败');

            return result;
        } catch (error) {
            console.error('[PreviewManager] API请求异常:', error);
            console.error('[PreviewManager] 异常详情:', {
                message: error.message,
                stack: error.stack,
                name: error.name
            });
            throw error;
        }
    },

    // 设置是否有修改
    setHasModifications(hasMods) {
        this.hasModifications = hasMods;
        this.updateButtonVisibility();
    },

    // 更新按钮显示状态
    updateButtonVisibility() {
        const currentPage = this.getCurrentPage();
        const hasExcelFile = this.hasExcelFile();

        console.log('[PreviewManager] 更新按钮显示:', {
            currentPage,
            hasModifications: this.hasModifications,
            hasExcelFile,
            isPreviewMode: this.isPreviewMode,
            isExcelPreviewMode: this.isExcelPreviewMode
        });

        // 数据库页面按钮：只要在数据库页面且有连接就显示
        const dbBtn = document.getElementById('preview-float-button');
        if (dbBtn) {
            const shouldShowDb = currentPage === 'database' && this.currentConnectionId;
            console.log('[PreviewManager] 数据库按钮:', shouldShowDb ? '显示' : '隐藏');

            if (shouldShowDb) {
                dbBtn.classList.remove('hidden');
            } else {
                dbBtn.classList.add('hidden');
                if (this.isPreviewMode) {
                    this.exitPreviewMode();
                }
            }
        }

        // Excel页面按钮
        const excelBtn = document.getElementById('excel-preview-float-button');
        if (excelBtn) {
            // Excel页面只要有Excel文件就显示按钮（修改状态通过API检查）
            const shouldShowExcel = currentPage === 'excel' && hasExcelFile;
            console.log('[PreviewManager] Excel按钮:', shouldShowExcel ? '显示' : '隐藏', { currentPage, hasExcelFile });

            if (shouldShowExcel) {
                excelBtn.classList.remove('hidden');
            } else {
                excelBtn.classList.add('hidden');
                if (this.isExcelPreviewMode) {
                    this.exitExcelPreviewMode();
                }
            }
        }
    },

    // 获取当前页面
    getCurrentPage() {
        const chatPage = document.getElementById('chat-page');
        const dbPage = document.getElementById('db-chat-page');

        if (chatPage && chatPage.classList.contains('active')) {
            return 'excel';
        } else if (dbPage && dbPage.classList.contains('active')) {
            return 'database';
        }
        return 'unknown';
    },

    // 检查是否在Excel页面
    isExcelPageActive() {
        const chatPage = document.getElementById('chat-page');
        return chatPage && chatPage.classList.contains('active');
    },

    // 检查是否有Excel文件正在预览
    hasExcelFile() {
        const excelPreview = document.getElementById('excel-preview');
        const uploadPrompt = document.getElementById('upload-prompt');

        // Excel预览区域可见且上传提示隐藏时，说明有Excel文件
        const hasPreview = excelPreview && (excelPreview.style.display === 'flex' || excelPreview.style.display === 'block');
        const uploadHidden = uploadPrompt && uploadPrompt.style.display === 'none';

        console.log('[PreviewManager] Excel文件检测:', { hasPreview, uploadHidden });

        return hasPreview && uploadHidden;
    },

    // 切换预览模式
    async togglePreviewMode() {
        if (this.isPreviewMode) {
            await this.exitPreviewMode();
        } else {
            await this.enterPreviewMode();
        }
    },

    // 进入预览模式
    async enterPreviewMode() {
        console.log('[PreviewManager] 进入预览模式');

        this.isPreviewMode = true;
        this.updateButtonText();

        // 重新加载当前表的数据（自动从临时表获取）
        await this.refreshCurrentTableData();

        // 添加预览模式样式
        this.addPreviewModeStyles();

        if (typeof showMessage === 'function') {
            showMessage('已进入预览模式，显示修改后的数据', 'info');
        }
    },

    // 退出预览模式
    async exitPreviewMode() {
        console.log('[PreviewManager] 退出预览模式');

        this.isPreviewMode = false;
        this.updateButtonText();

        // 强制从原表重新加载数据
        await this.refreshOriginalTableData();

        // 移除预览模式样式
        this.removePreviewModeStyles();

        if (typeof showMessage === 'function') {
            showMessage('已退出预览模式，显示原始数据', 'info');
        }
    },

    // 更新按钮文本
    updateButtonText() {
        // 更新数据库页面按钮
        const dbBtn = document.querySelector('#preview-float-button .preview-btn');
        if (dbBtn) {
            const dbIcon = dbBtn.querySelector('.btn-icon');
            const dbText = dbBtn.querySelector('.btn-text');

            if (this.isPreviewMode) {
                dbBtn.classList.add('preview-mode');
                if (dbIcon) dbIcon.textContent = '🔄';
                if (dbText) dbText.textContent = '查看原数据';
            } else {
                dbBtn.classList.remove('preview-mode');
                if (dbIcon) dbIcon.textContent = '👁️';
                if (dbText) dbText.textContent = '预览修改';
            }
        }

        // 更新Excel页面按钮
        const excelBtn = document.querySelector('#excel-preview-float-button .preview-btn');
        if (excelBtn) {
            const excelIcon = excelBtn.querySelector('.btn-icon');
            const excelText = excelBtn.querySelector('.btn-text');

            if (this.isExcelPreviewMode) {
                excelBtn.classList.add('preview-mode');
                if (excelIcon) excelIcon.textContent = '🔄';
                if (excelText) excelText.textContent = '查看原数据';
            } else {
                excelBtn.classList.remove('preview-mode');
                if (excelIcon) excelIcon.textContent = '👁️';
                if (excelText) excelText.textContent = '预览修改';
            }
        }
    },

    // 刷新当前表数据（从临时表获取）
    async refreshCurrentTableData() {
        const currentTable = this.getCurrentViewedTable();
        if (!currentTable) {
            console.warn('[PreviewManager] 未找到当前查看的表');
            return;
        }

        console.log('[PreviewManager] 刷新表数据（预览模式）:', currentTable);

        try {
            const requestId = generateRequestId();
            const sessionId = SessionManager.getSessionId() || '';
            const url = `${CONFIG.API_BASE_URL}/api/db/table/data`;
            const body = {
                requestId,
                sessionId,
                dbConnectId: this.currentConnectionId,
                tableName: currentTable,
                forceOriginal: false,
                pageNumber: 1,
                pageSize: 50
            };
            
            console.log('[PreviewManager] 刷新表数据请求体:', JSON.stringify(body, null, 2));

            const response = await apiRequest(url, {
                method: 'POST',
                body: JSON.stringify(body)
            });

            console.log('[PreviewManager] 刷新表数据响应:', response);

            if (response.success) {
                // 更新表格显示
                this.updateTableDisplay(response.result, currentTable);
            } else {
                console.error('[PreviewManager] 刷新表数据失败:', response.message);
                if (typeof showMessage === 'function') {
                    showMessage('刷新表数据失败: ' + response.message, 'error');
                }
            }
        } catch (error) {
            console.error('[PreviewManager] 刷新表数据异常:', error);
            if (typeof showMessage === 'function') {
                showMessage('刷新表数据异常', 'error');
            }
        }
    },

    // 刷新原始表数据
    async refreshOriginalTableData() {
        const currentTable = this.getCurrentViewedTable();
        if (!currentTable) {
            console.warn('[PreviewManager] 未找到当前查看的表');
            return;
        }

        console.log('[PreviewManager] 刷新原始表数据:', currentTable);

        try {
            // 强制从原表查询（使用forceOriginal=true参数）
            const response = await this.callGetTableDataWithForceOriginal(this.currentConnectionId, currentTable);

            if (response.success) {
                // 更新表格显示
                this.updateTableDisplay(response.result, currentTable);
            } else {
                console.error('[PreviewManager] 刷新原始表数据失败:', response.message);
                if (typeof showMessage === 'function') {
                    showMessage('刷新原始表数据失败: ' + response.message, 'error');
                }
            }
        } catch (error) {
            console.error('[PreviewManager] 刷新原始表数据异常:', error);
            if (typeof showMessage === 'function') {
                showMessage('刷新原始表数据异常', 'error');
            }
        }
    },

    // 强制从原表获取数据
    async callGetTableDataWithForceOriginal(connectionId, tableName) {
        const requestId = generateRequestId();
        const sessionId = SessionManager.getSessionId() || '';

        const url = `${CONFIG.API_BASE_URL}/api/db/table/data`;
        const body = {
            requestId,
            sessionId,
            dbConnectId: connectionId,
            tableName,
            forceOriginal: true
        };

        return await apiRequest(url, {
            method: 'POST',
            body: JSON.stringify(body)
        });
    },

    // 更新表格显示
    updateTableDisplay(apiResult, tableName) {
        console.log('[PreviewManager] updateTableDisplay 被调用:', { apiResult, tableName });

        if (!apiResult) {
            console.warn('[PreviewManager] updateTableDisplay: API结果为空');
            return;
        }

        try {
            // 转换后端返回的数据格式为前端期望的格式
            let tableSchema = null;

            // 检查API结果格式 - 后端返回的是 response.result = {tableSchema: {...}}
            if (apiResult.tableSchema) {
                tableSchema = {
                    tableName: tableName || this.getCurrentViewedTable() || '表', // 使用传入的表名或从当前状态获取
                    columnInfo: apiResult.tableSchema.columnInfo || [],
                    tableData: apiResult.tableSchema.tableData || []
                };
            }
            // 检查是否已经是前端期望的格式
            else if (apiResult.tableName || apiResult.columnInfo || apiResult.tableData) {
                tableSchema = {
                    tableName: tableName || apiResult.tableName || this.getCurrentViewedTable() || '表',
                    columnInfo: apiResult.columnInfo || [],
                    tableData: apiResult.tableData || []
                };
            }

            if (!tableSchema) {
                console.warn('[PreviewManager] updateTableDisplay: 无法解析表数据格式');
                return;
            }

            console.log('[PreviewManager] 转换后的表数据:', {
                tableName: tableSchema.tableName,
                columnCount: tableSchema.columnInfo ? tableSchema.columnInfo.length : 0,
                rowCount: tableSchema.tableData ? tableSchema.tableData.length : 0
            });

            // 调用全局的 displayTablePreview 函数
            if (typeof displayTablePreview === 'function') {
                displayTablePreview(tableSchema);
                console.log('[PreviewManager] 表格显示已更新');
            } else {
                console.error('[PreviewManager] displayTablePreview 函数未找到');
            }
        } catch (error) {
            console.error('[PreviewManager] updateTableDisplay 异常:', error);
        }
    },

    // 获取当前查看的表名
    getCurrentViewedTable() {
        // 从APP_STATE或当前UI状态获取
        return APP_STATE.databases?.current?.currentTable ||
               document.getElementById('db-table-select')?.value;
    },

    // 添加预览模式样式
    addPreviewModeStyles() {
        const previewContainer = document.getElementById('table-preview-content');
        if (previewContainer) {
            previewContainer.classList.add('table-preview-mode');
        }
    },

    // 移除预览模式样式
    removePreviewModeStyles() {
        const previewContainer = document.getElementById('table-preview-content');
        if (previewContainer) {
            previewContainer.classList.remove('table-preview-mode');
        }
    },

    // 处理AI消息完成
    onMessageCompleted(content, messageId) {
        console.log('[PreviewManager] 收到messageCompleted事件，消息ID:', messageId);
        console.log('[PreviewManager] 消息内容长度:', content.length);

        // 检查消息内容是否包含SQL执行信息
        // 这里需要解析AI返回的内容，看是否有SQL执行相关的标记

        // 检查是否包含SQL执行相关的标记或内容
        const hasSQLExecution = this.detectSQLExecution(content);
        console.log('[PreviewManager] 检测SQL执行结果:', hasSQLExecution);

        if (hasSQLExecution) {
            console.log('[PreviewManager] 检测到SQL执行，延迟检查修改状态');

            // 延迟检查修改状态，给后端处理时间
            setTimeout(() => {
                this.checkModificationStatus();
            }, 1500); // 稍微增加延迟时间
        }
    },

    // 检测消息内容是否包含SQL执行
    detectSQLExecution(content) {
        // 检查是否包含SQL相关的标记或内容
        // 这里可以根据实际的AI响应格式来调整检测逻辑

        // 方法1：检查是否包含SQL关键词
        const sqlKeywords = ['SELECT', 'INSERT', 'UPDATE', 'DELETE', 'CREATE', 'DROP', 'ALTER'];
        const upperContent = content.toUpperCase();
        const hasSQL = sqlKeywords.some(keyword => upperContent.includes(keyword));

        // 方法2：检查是否包含执行成功的标记
        const hasExecutionMark = content.includes('执行成功') ||
                                content.includes('执行完成') ||
                                content.includes('SQL执行');

        // 方法3：检查是否包含数据库操作相关的响应格式
        const hasDatabaseResponse = content.includes('<CHART_DATA>') ||
                                   content.includes('数据库操作');

        return hasSQL || hasExecutionMark || hasDatabaseResponse;
    },

    // 处理SQL执行完成（保留接口以备将来使用）
    onSQLExecuted(sql, result) {
        // 检查是否是非查询SQL（修改类）
        if (!result.is_query && result.error_code === 0) {
            console.log('[PreviewManager] 检测到修改类SQL执行，刷新状态');

            // 延迟检查修改状态，给后端处理时间
            setTimeout(() => {
                this.checkModificationStatus();
            }, 1000);
        }
    },

    // 只在完整数据返回后切换按钮和样式。加载失败时保留原画面，方便用户重试。
    async toggleExcelPreviewMode() {
        try {
            if (this.isExcelPreviewMode) {
                await this.exitExcelPreviewMode();
            } else {
                await this.enterExcelPreviewMode();
            }
        } catch (error) {
            showMessage(error.message || '切换 Excel 预览失败', 'error');
        }
    },

    async enterExcelPreviewMode() {
        //1.共享连接的修改状态覆盖多个文件，不能根据副表总数推断当前工作簿改了几张表。
        const fileId = APP_STATE.currentFile?.id;
        if (!fileId || !this.hasExcelFile()) return;
        const status = await this.callGetConnectionStatus('excel_default');
        if (!status.success || !status.result) {
            throw new Error(status.message || '获取修改状态失败');
        }
        if (APP_STATE.currentFile?.id !== fileId) return;
        if (!status.result.hasModifications) {
            showMessage('当前没有修改的数据', 'info');
            return;
        }

        //2.查询期间如果用户切换了文件，丢弃旧工作簿的响应。
        const response = await this.loadModifiedExcelPage(fileId, 1, 50);
        if (APP_STATE.currentFile?.id !== fileId) return;
        this.excelPreviewFileId = fileId;
        displayExcelPreview(response.result);
        this.updateButtonText();
        this.addExcelPreviewModeStyles();
    },

    async exitExcelPreviewMode() {
        const fileId = this.excelPreviewFileId;
        // 文件服务已按原表返回所有工作表和分页信息，无需再逐表请求数据库。
        if (fileId && APP_STATE.currentFile?.id === fileId && this.getCurrentPage() === 'excel' && this.hasExcelFile()) {
            const response = await FileAPI.previewExcel(fileId, 1, 50, true);
            if (APP_STATE.currentFile?.id !== fileId || this.excelPreviewFileId !== fileId) return;
            if (!response.success || !response.result?.excelData?.sheets) {
                throw new Error(response.message || '获取原始工作表失败');
            }
            displayExcelPreview(response.result);
        }
        this.excelPreviewFileId = null;
        this.updateButtonText();
        this.removeExcelPreviewModeStyles();
    },

    // 添加Excel预览模式样式
    addExcelPreviewModeStyles() {
        const excelPreview = document.getElementById('excel-preview');
        if (excelPreview) {
            excelPreview.classList.add('table-preview-mode');
        }
    },

    // 移除Excel预览模式样式
    removeExcelPreviewModeStyles() {
        const excelPreview = document.getElementById('excel-preview');
        if (excelPreview) {
            excelPreview.classList.remove('table-preview-mode');
        }
    },

    // 进入修改预览和后续翻页共用同一条查询路径，返回与文件预览相同的工作簿结构。
    async loadModifiedExcelPage(fileId, pageNumber, pageSize) {
        //1.两个列表都按工作簿顺序返回。映射不完整时停止查询，防止把数据展示在错误的标签下。
        let workbook = APP_STATE.currentFile?.data;
        // 恢复历史会话时可能只有文件 ID。先读取原始预览，取得工作表名称和排列顺序。
        if (!workbook && APP_STATE.currentFile?.id === fileId) {
            const original = await FileAPI.previewExcel(fileId, 1, pageSize, true);
            if (!original.success) throw new Error(original.message || '获取原始工作表失败');
            workbook = original.result;
        }
        const sheets = workbook?.excelData?.sheets;
        if (workbook?.fileId !== fileId || !Array.isArray(sheets)) {
            throw new Error('当前文件缺少工作表信息');
        }
        const mapping = await FileAPI.getWorksheetDbTables(fileId);
        const tables = mapping.result?.worksheetDbTables;
        if (!mapping.success || !Array.isArray(tables) || tables.length !== sheets.length ||
            tables.some(name => typeof name !== 'string' || !name)) {
            throw new Error(mapping.message || '工作表与数据库表的映射不完整');
        }

        //2.只传原表的真实名称，由数据库服务选择本用户的副表。未修改的工作表会自动读取原表。
        const modifiedSheets = [];
        for (const [index, sheet] of sheets.entries()) {
            const response = await getTableData('excel_default', tables[index], pageNumber, pageSize);
            const schema = response.result?.tableSchema;
            const page = schema?.tableData;
            if (!response.success || !Array.isArray(schema?.columnInfo) || !Array.isArray(page?.rows)) {
                throw new Error(response.message || '获取工作表数据失败');
            }
            // 总行数和总页数来自数据库，当前页只有部分数据，不能用 rows.length 推算。
            modifiedSheets.push({
                name: sheet.name,
                columns: schema.columnInfo.map(column => column.name),
                colCount: schema.columnInfo.length,
                data: page.rows,
                totalRows: page.totalRows,
                currentPage: page.currentPage,
                totalPages: page.totalPages,
                pageSize: page.pageSize
            });
        }
        return { success: true, result: { ...workbook, excelData: { sheets: modifiedSheets } } };
    },

    // 绑定拖拽事件
    bindDragEvents() {
        // 为所有预览按钮绑定拖拽事件
        const buttons = document.querySelectorAll('.preview-float-btn[draggable="true"]');

        buttons.forEach(button => {
            // 开始拖拽
            button.addEventListener('dragstart', (e) => {
                this.handleDragStart(e, button);
            });

            // 拖拽结束
            button.addEventListener('dragend', (e) => {
                this.handleDragEnd(e, button);
            });
        });

        // 全局拖拽悬停事件（用于放置）
        document.addEventListener('dragover', (e) => {
            e.preventDefault(); // 允许放置
        });

        document.addEventListener('drop', (e) => {
            e.preventDefault(); // 防止默认行为
        });
    },

    // 处理拖拽开始
    handleDragStart(e, element) {
        console.log('[PreviewManager] 开始拖拽');

        this.draggedElement = element;
        element.classList.add('dragging');

        // 计算鼠标在元素内的偏移量
        const rect = element.getBoundingClientRect();
        this.dragOffset.x = e.clientX - rect.left;
        this.dragOffset.y = e.clientY - rect.top;

        // 设置拖拽数据
        e.dataTransfer.effectAllowed = 'move';
        e.dataTransfer.setData('text/html', element.outerHTML);
    },

    // 处理拖拽结束
    handleDragEnd(e, element) {
        console.log('[PreviewManager] 结束拖拽');

        element.classList.remove('dragging');

        // 计算新位置
        const newX = e.clientX - this.dragOffset.x;
        const newY = e.clientY - this.dragOffset.y;

        // 确保不超出视窗边界
        const maxX = window.innerWidth - element.offsetWidth;
        const maxY = window.innerHeight - element.offsetHeight;

        const clampedX = Math.max(0, Math.min(newX, maxX));
        const clampedY = Math.max(0, Math.min(newY, maxY));

        // 应用新位置
        element.style.left = clampedX + 'px';
        element.style.top = clampedY + 'px';
        element.style.right = 'auto';
        element.style.bottom = 'auto';
        element.style.position = 'fixed';

        this.draggedElement = null;

        // 保存位置到localStorage
        this.saveButtonPosition(element.id, clampedX, clampedY);
    },

    // 保存按钮位置
    saveButtonPosition(buttonId, x, y) {
        const positions = JSON.parse(localStorage.getItem('previewButtonPositions') || '{}');
        positions[buttonId] = { x, y };
        localStorage.setItem('previewButtonPositions', JSON.stringify(positions));
    },

    // 恢复按钮位置
    restoreButtonPositions() {
        const positions = JSON.parse(localStorage.getItem('previewButtonPositions') || '{}');

        Object.keys(positions).forEach(buttonId => {
            const button = document.getElementById(buttonId);
            const pos = positions[buttonId];

            if (button && pos) {
                button.style.left = pos.x + 'px';
                button.style.top = pos.y + 'px';
                button.style.right = 'auto';
                button.style.bottom = 'auto';
                button.style.position = 'fixed';
            }
        });
    }
};

// 全局函数供HTML调用
function togglePreviewMode() {
    console.log('[Global] togglePreviewMode 被调用');
    if (PreviewManager && PreviewManager.togglePreviewMode) {
        PreviewManager.togglePreviewMode().catch(error => {
            console.error('[Global] togglePreviewMode 错误:', error);
        });
    } else {
        console.error('[Global] PreviewManager 没有初始化');
    }
}

function toggleExcelPreviewMode() {
    console.log('[Global] toggleExcelPreviewMode 被调用');
    if (PreviewManager && PreviewManager.toggleExcelPreviewMode) {
        PreviewManager.toggleExcelPreviewMode().catch(error => {
            console.error('[Global] toggleExcelPreviewMode 错误:', error);
        });
    } else {
        console.error('[Global] PreviewManager 没有初始化或没有toggleExcelPreviewMode方法');
    }
}

// 页面加载完成后初始化
document.addEventListener('DOMContentLoaded', function() {
    console.log('[PreviewManager] DOMContentLoaded事件触发');
    PreviewManager.init();
});

// 如果DOM已经加载完成，立即初始化（防止事件错过）
if (document.readyState === 'loading') {
    console.log('[PreviewManager] DOM仍在加载，等待DOMContentLoaded');
} else {
    console.log('[PreviewManager] DOM已加载，立即初始化');
    PreviewManager.init();
}


// Toast提示功能由utils.js中的showMessage函数提供

// 导出给其他模块使用
window.PreviewManager = PreviewManager;
