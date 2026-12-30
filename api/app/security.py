import hmac
from typing import Optional

from fastapi import Depends, Header, HTTPException, status
from fastapi.security import HTTPAuthorizationCredentials, HTTPBearer

from api.app.config import get_settings

_bearer_scheme = HTTPBearer(auto_error=False)


def _extract_token(
    creds: Optional[HTTPAuthorizationCredentials] = Depends(_bearer_scheme),
    x_api_key: Optional[str] = Header(default=None, alias="X-API-Key"),
) -> Optional[str]:
    if creds and creds.credentials:
        return creds.credentials
    if x_api_key:
        return x_api_key
    return None


def resolve_role(token: Optional[str]) -> Optional[str]:
    if not token:
        return None
    settings = get_settings()
    if hmac.compare_digest(token, settings.admin_token):
        return "admin"
    if hmac.compare_digest(token, settings.viewer_token):
        return "viewer"
    return None


def require_management_role(token: Optional[str] = Depends(_extract_token)) -> str:
    """Require authenticated admin credentials for mutating device actions."""
    if not token:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Missing management authentication token",
            headers={"WWW-Authenticate": "Bearer"},
        )
    role = resolve_role(token)
    if role is None:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="Invalid authentication token",
            headers={"WWW-Authenticate": "Bearer"},
        )
    if role != "admin":
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="Insufficient permissions: admin role required for device management actions",
        )
    return role
