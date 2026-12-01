export interface SessionResources {
  start(): Promise<number>;
  stop(id: number): Promise<void>;
  keepScreenOn(enabled: boolean): Promise<boolean | null>;
}

export class LifecycleState {
  active: boolean = false;
  foreground: boolean = true;
  keepScreenOn: boolean | null = null;
  taskId: number = -1;
  taskState: string = 'idle';
  detail: string = '';
}

interface TaskNotice {
  cancelled: boolean;
  suspended: boolean;
  detail: string;
}

// A single serialized resource owner: a late grant must be released after Stop.
export class SessionLifecycle {
  state: LifecycleState = new LifecycleState();
  private resources: SessionResources | null;
  private requestedResources: SessionResources | null;
  private event: (message: string) => void;
  private queue: Promise<void> = Promise.resolve();
  private owned: boolean = false;
  private blocked: boolean = false;
  private grantNotices: Map<number, TaskNotice> = new Map();

  constructor(resources: SessionResources | null, event: (message: string) => void) {
    this.resources = resources;
    this.requestedResources = resources;
    this.event = event;
  }

  replaceWindow(resources: SessionResources | null): void {
    this.requestedResources = resources;
    if (this.state.active) this.event('投屏会话结束');
    this.state.active = false;
    this.state.foreground = true;
    this.blocked = false;
    this.schedule();
  }

  ownsResources(resources: SessionResources): boolean {
    return resources === this.requestedResources && resources === this.resources;
  }

  setActive(active: boolean): void {
    if (this.state.active === active) {
      if (!active && this.state.taskState === 'release_failed') this.schedule();
      return;
    }
    this.state.active = active;
    if (active) this.blocked = false;
    this.event(active ? '投屏会话开始' : '投屏会话结束');
    this.schedule();
  }

  setForeground(foreground: boolean): void {
    this.state.foreground = foreground;
    if (foreground && !this.owned) this.blocked = false;
    this.event(foreground ? '应用进入前台' : '应用进入后台');
    this.schedule();
  }

  retry(): void {
    if (!this.state.foreground) return;
    if (!this.state.active || this.state.taskState === 'release_failed') {
      this.schedule();
      return;
    }
    if (this.owned) return;
    this.blocked = false;
    this.schedule();
  }

  cancelled(id: number, reason: string): void {
    if (this.state.taskState === 'requesting') {
      this.grantNotices.set(id, { cancelled: true, suspended: false, detail: reason });
      return;
    }
    if (id !== this.state.taskId) return;
    if (this.state.taskState === 'release_failed') {
      // A task cancellation does not prove the remaining media resources were released.
      this.blocked = true;
      this.event(reason);
      return;
    }
    this.owned = false;
    this.state.taskId = -1;
    this.state.taskState = 'cancelled';
    this.state.detail = reason;
    this.blocked = true;
    this.event(reason);
  }

  suspended(id: number, suspended: boolean, reason: string): void {
    if (this.state.taskState === 'requesting') {
      if (!this.grantNotices.get(id)?.cancelled) {
        this.grantNotices.set(id, { cancelled: false, suspended: suspended, detail: reason });
      }
      return;
    }
    if (!this.owned || id !== this.state.taskId || this.state.taskState === 'release_failed') return;
    this.state.taskState = suspended ? 'suspended' : 'active';
    this.state.detail = suspended ? reason : '';
    this.event(suspended ? reason : '系统恢复后台任务');
  }

  settled(): Promise<void> { return this.queue; }

  private async release(resources: SessionResources): Promise<boolean> {
    try {
      await resources.stop(this.state.taskId);
      this.owned = false;
      this.state.taskId = -1;
      this.state.taskState = 'idle';
      this.state.detail = '';
      return true;
    } catch (e) {
      this.state.taskState = 'release_failed';
      this.state.detail = (e as Error).message;
      this.event('会话资源释放失败，保留清理状态：' + this.state.detail);
      return false;
    }
  }

  private schedule(): void {
    this.queue = this.queue.then(async () => {
      // Platform calls may still be using the retiring ability. Release through
      // that same window and context before handing this queue to its successor.
      if (this.resources !== this.requestedResources) {
        if (this.resources !== null) {
          this.state.keepScreenOn = await this.resources.keepScreenOn(false);
          if (!await this.release(this.resources)) return;
        }
        this.resources = this.requestedResources;
        this.blocked = false;
      }
      const resources = this.resources;
      if (resources === null) {
        this.state.keepScreenOn = null;
        return;
      }
      this.state.keepScreenOn = await resources.keepScreenOn(this.state.active && this.state.foreground);
      if (!this.ownsResources(resources)) return;
      // Do not create a replacement until the previous resources are released.
      if (this.state.taskState === 'release_failed' && !await this.release(resources)) return;
      if (this.ownsResources(resources) && this.state.active && this.state.foreground && !this.owned && !this.blocked) {
        this.state.taskState = 'requesting';
        this.grantNotices.clear();
        try {
          const id = await resources.start();
          this.state.taskId = id;
          this.owned = true;
          const notice = this.grantNotices.get(id);
          if (id >= 0 && notice?.cancelled) {
            this.blocked = true;
            if (await this.release(resources)) {
              this.state.taskState = 'cancelled';
              this.state.detail = notice.detail;
              this.event(notice.detail);
            }
          } else {
            this.state.taskState = notice?.suspended ? 'suspended' : 'active';
            this.state.detail = notice?.suspended ? notice.detail : '';
            this.event('后台任务已申请 id=' + id);
            if (notice?.suspended) this.event(notice.detail);
          }
        } catch (e) {
          this.blocked = true;
          this.state.taskState = 'failed';
          this.state.detail = (e as Error).message;
          this.event('后台任务申请失败：' + this.state.detail);
        } finally {
          this.grantNotices.clear();
        }
      }
      if (!this.ownsResources(resources)) return;
      if (!this.state.active) await this.release(resources);
      // Desired state may have changed while platform calls were pending.
      this.state.keepScreenOn = await resources.keepScreenOn(this.ownsResources(resources) && this.state.active && this.state.foreground);
    }).catch((e: Error) => {
      this.state.detail = e.message;
      this.event('会话资源操作失败：' + e.message);
    });
  }
}
